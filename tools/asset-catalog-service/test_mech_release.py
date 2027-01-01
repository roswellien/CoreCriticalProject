"""Unit tests for fail-closed MW3 Remastered Models publication and catalog deploy gate."""

from __future__ import annotations

import base64
import hashlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any
from unittest import mock

# Allow running via `python -m unittest tools/asset-catalog-service/test_mech_release.py`
# from the repository root as well as from inside tools/asset-catalog-service.
_SERVICE_DIR = str(Path(__file__).resolve().parent)
if _SERVICE_DIR not in sys.path:
    sys.path.insert(0, _SERVICE_DIR)

import mech_release


class FakeClientError(Exception):
    """Minimal botocore.exceptions.ClientError stand-in."""

    def __init__(self, code: str, status: int, message: str = "") -> None:
        super().__init__(message or f"{code} ({status})")
        self.response = {
            "Error": {"Code": code, "Message": message or code},
            "ResponseMetadata": {"HTTPStatusCode": status},
        }


class FakeR2Client:
    """In-memory boto3-compatible S3/R2 client for fail-closed publication tests."""

    def __init__(
        self,
        *,
        bucket: str,
        initial_objects: dict[str, bytes] | None = None,
        initial_etags: dict[str, str] | None = None,
        completed_etag: str | None = None,
        fail_on_upload_part: int | None = None,
        corrupt_completed_bytes: bytes | None = None,
        race_insert_before_complete: bytes | None = None,
    ) -> None:
        self.bucket = bucket
        self.objects: dict[str, bytes] = {}
        self.etags: dict[str, str] = {}
        self.put_calls: list[dict[str, Any]] = []
        self.create_calls: list[dict[str, Any]] = []
        self.upload_part_calls: list[dict[str, Any]] = []
        self.complete_calls: list[dict[str, Any]] = []
        self.abort_calls: list[dict[str, Any]] = []
        self.active_uploads: dict[str, tuple[str, dict[int, bytes]]] = {}
        self._etag_counter = 0
        self._upload_counter = 0
        self._completed_etag = completed_etag
        self._fail_on_upload_part = fail_on_upload_part
        self._corrupt_completed_bytes = corrupt_completed_bytes
        self._race_insert_before_complete = race_insert_before_complete

        for key, data in (initial_objects or {}).items():
            custom_etag = (initial_etags or {}).get(key)
            self._store(key, data, etag=custom_etag)

    def _store(self, key: str, data: bytes, *, etag: str | None = None) -> str:
        self._etag_counter += 1
        stored_etag = etag if etag is not None else f'"etag-{self._etag_counter}"'
        self.objects[key] = data
        self.etags[key] = stored_etag
        return stored_etag

    def _check_bucket(self, bucket: str) -> None:
        if bucket != self.bucket:
            raise FakeClientError("NoSuchBucket", 404, f"Unexpected bucket: {bucket}")

    def head_object(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        key = kwargs["Key"]
        if key not in self.objects:
            raise FakeClientError("404", 404, f"Not found: {key}")
        return {"ContentLength": len(self.objects[key]), "ETag": self.etags[key]}

    def create_multipart_upload(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        self._upload_counter += 1
        upload_id = f"upload-{self._upload_counter}"
        self.create_calls.append(dict(kwargs))
        self.active_uploads[upload_id] = (kwargs["Key"], {})
        return {"UploadId": upload_id}

    def upload_part(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        upload_id = kwargs["UploadId"]
        part_number = kwargs["PartNumber"]
        body = kwargs["Body"]
        self.upload_part_calls.append(
            {"Key": kwargs["Key"], "UploadId": upload_id, "PartNumber": part_number}
        )
        if self._fail_on_upload_part == part_number:
            raise FakeClientError("InternalError", 500, "Simulated upload_part failure")
        key, parts = self.active_uploads[upload_id]
        if key != kwargs["Key"]:
            raise FakeClientError("NoSuchUpload", 404, "Key mismatch")
        parts[part_number] = bytes(body)
        part_etag = f'"part-{part_number}-{hashlib.md5(body).hexdigest()}"'
        return {"ETag": part_etag}

    def complete_multipart_upload(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        upload_id = kwargs["UploadId"]
        key = kwargs["Key"]
        self.complete_calls.append(dict(kwargs))
        if self._race_insert_before_complete is not None and key not in self.objects:
            self._store(key, self._race_insert_before_complete)
        if kwargs.get("IfNoneMatch") == "*" and key in self.objects:
            raise FakeClientError("PreconditionFailed", 412, "Object already exists")
        stored_key, parts = self.active_uploads.pop(upload_id)
        if stored_key != key:
            raise FakeClientError("NoSuchUpload", 404, "Key mismatch")
        assembled = b"".join(parts[p["PartNumber"]] for p in kwargs["MultipartUpload"]["Parts"])
        final_bytes = (
            self._corrupt_completed_bytes
            if self._corrupt_completed_bytes is not None
            else assembled
        )
        etag = self._store(key, final_bytes, etag=self._completed_etag)
        return {"ETag": etag}

    def abort_multipart_upload(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        self.abort_calls.append(dict(kwargs))
        self.active_uploads.pop(kwargs["UploadId"], None)
        return {}

    def get_object(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        key = kwargs["Key"]
        if key not in self.objects:
            raise FakeClientError("NoSuchKey", 404, f"Missing: {key}")
        return {"Body": io.BytesIO(self.objects[key]), "ETag": self.etags[key]}

    def put_object(self, **kwargs: Any) -> dict[str, Any]:
        self._check_bucket(kwargs["Bucket"])
        key = kwargs["Key"]
        if "IfMatch" in kwargs and (
            key not in self.etags or self.etags[key] != kwargs["IfMatch"]
        ):
            raise FakeClientError("PreconditionFailed", 412, "ETag mismatch")
        etag = self._store(key, bytes(kwargs["Body"]))
        self.put_calls.append(dict(kwargs))
        return {"ETag": etag}


def _make_old_153_rows() -> tuple[list[dict[str, Any]], list[str], list[str]]:
    r1_url = (
        "https://playtest.corecritical.dev/"
        "packs/2026-10-21-r1/mw3-remastered-models-1.5.3.mw3pack"
    )
    r2_url = (
        "https://playtest.corecritical.dev/"
        "packs/2026-10-21-r2/mw3-remastered-models-1.5.3.mw3pack"
    )
    json_rows = [
        {
            "id": "com.mw3remaster.mw5-mechs",
            "file": "mw3-remastered-models-1.5.3.mw3pack",
            "name": "MW3 Remastered Models",
            "version": "1.5.3",
            "bytes": 1700000000,
            "sha256": "1" * 64,
            "key": "packs/2026-10-21-r1/mw3-remastered-models-1.5.3.mw3pack",
            "url": r1_url,
            "category": "models",
            "description": "Previous R1 mech models.",
            "install_note": "Legacy 1.5.3 R1 build.",
        },
        {
            "id": "com.mw3remaster.mw5-mechs",
            "file": "mw3-remastered-models-1.5.3.mw3pack",
            "name": "MW3 Remastered Models",
            "version": "1.5.3",
            "bytes": 1700000001,
            "sha256": "2" * 64,
            "key": "packs/2026-10-21-r2/mw3-remastered-models-1.5.3.mw3pack",
            "url": r2_url,
            "category": "models",
            "description": "Previous R2 mech models.",
            "install_note": "Legacy 1.5.3 R2 build.",
        },
    ]
    html_rows = [
        (
            f'<tr data-category="models"><td><a href="{r1_url}">MW3 Remastered Models</a>'
            "<br><small>Version 1.5.3 &middot; Legacy 1.5.3 R1 build.</small></td>"
            "<td>1.70 GB</td></tr>"
        ),
        (
            f'<tr data-category="models"><td><a href="{r2_url}">MW3 Remastered Models</a>'
            "<br><small>Version 1.5.3 &middot; Legacy 1.5.3 R2 build.</small></td>"
            "<td>1.70 GB</td></tr>"
        ),
    ]
    sum_lines = [
        f"{'1' * 64}  packs/2026-10-21-r1/mw3-remastered-models-1.5.3.mw3pack",
        f"{'2' * 64}  packs/2026-10-21-r2/mw3-remastered-models-1.5.3.mw3pack",
    ]
    return json_rows, html_rows, sum_lines


def _make_live_listings(
    *,
    include_published_lock: (
        mech_release.ProtectedMechReleaseLock | mech_release.MechReleaseLock | None
    ) = None,
) -> dict[str, bytes]:
    old_json_rows, old_html_rows, old_sum_lines = _make_old_153_rows()
    other_url = (
        "https://playtest.corecritical.dev/"
        "packs/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack"
    )
    html_rows = list(old_html_rows) + [
        (
            f'<tr data-category="textures"><td><a href="{other_url}">Operation 1 Textures</a>'
            "<br><small>Version 1.3.0 &middot; Environment lighting update.</small></td>"
            "<td>0.45 GB</td></tr>"
        )
    ]
    packs_rows = list(old_json_rows) + [
        {
            "id": "com.mw3remaster.operation1-textures",
            "file": "operation1-textures-1.3.0.mw3pack",
            "name": "Operation 1 Textures",
            "version": "1.3.0",
            "bytes": 1234,
            "sha256": "a" * 64,
            "key": "packs/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack",
            "url": other_url,
            "category": "textures",
            "description": "Operation 1 textures.",
            "install_note": "Environment lighting update.",
        }
    ]
    sum_lines = list(old_sum_lines) + [
        f"{'a' * 64}  packs/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack"
    ]
    if include_published_lock is not None:
        html_rows.insert(0, include_published_lock.protected_listing_html_table_row())
        packs_rows.insert(0, include_published_lock.protected_listing_json_row())
        sum_lines.insert(0, include_published_lock.protected_listing_checksum_line())

    html_body = "\n".join(html_rows)
    html_text = (
        "<!doctype html>\n<html><body>\n<h1>Playtest Packs</h1>\n"
        f"<table><tbody>\n{html_body}\n</tbody></table>\n</body></html>\n"
    )
    json_text = (
        json.dumps(
            {
                "channel": "playtest",
                "unrelated_meta": {"preserved": True},
                "packs": packs_rows,
            },
            indent=2,
        )
        + "\n"
    )
    sums_text = "\n".join(sum_lines) + "\n"
    objects: dict[str, bytes] = {}
    for prefix in mech_release.ALLOWED_LISTING_PREFIXES:
        objects[f"{prefix}/index.html"] = html_text.encode("utf-8")
        objects[f"{prefix}/packs.json"] = json_text.encode("utf-8")
        objects[f"{prefix}/SHA256SUMS.txt"] = sums_text.encode("utf-8")
    return objects


# Literal copies of the reviewed values, so a changed lock cannot change the expectation too.
CATALOG_HOST = "https://core-critical-asset-catalog.jcblackwell84.workers.dev"


def _make_previous_catalog_entry() -> dict[str, Any]:
    """The 1.5.6 entry exactly as the live signed catalog (sequence 20261223181545) has it."""
    return {
        "id": "com.mw3remaster.mw5-mechs",
        "game_id": "mw3",
        "version": "1.5.6",
        "minimum_runtime_version": "1.0.72",
        "archive": {
            "url": (
                f"{CATALOG_HOST}/packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack"
            ),
            "filename": "mw3-remastered-models-1.5.6.mw3pack",
            "bytes": 1824115632,
            "sha256": "1c50cc1fbc5323df55c7625499dbe98bab8177cc3113da10318e58e27b103a12",
        },
        "installed_manifest_sha256s": [
            "1960eae900483b570f0ec2c91743068be0dc9b152ac96122f5c6fe2070e361a6",
            "269961f27e218e6887e124ec983d703c90c415d9ab4458d7814d973f8ad0543c",
            "25a8c05dcb9b0e8c5fb8e4290386aefb6deb4d8d6b06d2ba3b298150bb29ed1b",
            "0ae652e865ea0c6088e45dcfa81e1b377c6164eb0c97f41b06dd06098c9caadb",
            "9721c44ae673be2af0f1c2e0c4b82ccec821b4d5595b459141ccb0ac0006d7db",
            "34751d60bdf9239b08702f937f8a4d804d191b66509f81aebdcb258733b9e1f2",
        ],
        "bundled_runtime_capabilities": {
            "prepared-mechs": 1,
            "mesh-payload": 7,
            "normal-map": 2,
            "surface-materials": 1,
            "pack-store-container": 1,
            "mech-headlights": 2,
        },
    }


def _make_official_catalog_entry() -> dict[str, Any]:
    """The 1.5.7 entry to sign: also upgrades 1.5.6 and needs the Thor muzzle capability."""
    entry = _make_previous_catalog_entry()
    entry["version"] = "1.5.7"
    entry["minimum_runtime_version"] = "1.0.79"
    entry["archive"] = {
        "url": f"{CATALOG_HOST}/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        "filename": "mw3-remastered-models-1.5.7.mw3pack",
        "bytes": 1824114650,
        "sha256": "5f408eda1b3cb20ba4343c4b035ccce827e8c58eeb502c97a766df2c7c1a113a",
    }
    entry["installed_manifest_sha256s"].append(
        "278e4d125e5d333906cee046ad3e91b0a41f6a963f941c1520ef93bf73202ec8"
    )
    entry["bundled_runtime_capabilities"]["thor-visual-muzzle"] = 1
    return entry


def _make_unrelated_catalog_entries() -> list[dict[str, Any]]:
    specs = (
        ("com.mw3remaster.operation1-textures", "mw3", "1.3.0", "op1-textures-1.3.0.mw3pack", "b"),
        ("com.mw3remaster.operation2-textures", "mw3", "1.3.0", "op2-textures-1.3.0.mw3pack", "c"),
        ("com.mw3remaster.operation3-textures", "mw3", "1.3.0", "op3-textures-1.3.0.mw3pack", "d"),
        ("com.mw3remaster.operation4-textures", "mw3", "1.3.0", "op4-textures-1.3.0.mw3pack", "e"),
        ("com.mw3remaster.audio-remaster", "mw3", "1.2.0", "mw3-audio-1.2.0.mw3pack", "f"),
        ("com.mw3remaster.pirates-moon-textures", "mw3-pm", "1.1.0", "pm-tex-1.1.0.mw3pack", "9"),
    )
    return [
        {
            "id": pack_id,
            "game_id": game_id,
            "version": version,
            "archive": {
                "filename": filename,
                "url": (
                    "https://core-critical-asset-catalog.jcblackwell84.workers.dev/"
                    f"packs/2026-12-05-env-lighting-r1/{filename}"
                ),
                "bytes": 987654 + idx,
                "sha256": ch * 64,
            },
        }
        for idx, (pack_id, game_id, version, filename, ch) in enumerate(specs)
    ]


def _wrap_catalog_envelope(payload_obj: dict[str, Any]) -> str:
    payload_bytes = json.dumps(payload_obj, separators=(",", ":")).encode("utf-8")
    envelope = {
        "key_id": "playtest-ed25519-1",
        "payload": base64.b64encode(payload_bytes).decode("ascii"),
        "signature": "independent-signature-verified-elsewhere",
    }
    return json.dumps(envelope, indent=2) + "\n"


def _make_fixture_lock(
    payload: bytes,
    *,
    etag: str | None = "fixture-etag-28",
) -> mech_release.ProtectedMechReleaseLock:
    real = mech_release.PROTECTED_MECH_RELEASE
    return mech_release.ProtectedMechReleaseLock(
        pack_id=real.pack_id,
        game_id=real.game_id,
        version=real.version,
        name=real.name,
        category=real.category,
        description=real.description,
        install_note=real.install_note,
        size_label=real.size_label,
        bucket=real.bucket,
        release_prefix=real.release_prefix,
        filename=real.filename,
        bytes=len(payload),
        sha256=hashlib.sha256(payload).hexdigest(),
        etag=etag,
        protected_site_origin=real.protected_site_origin,
    )


class TestOfficialLockPin(unittest.TestCase):
    def test_exact_reviewed_1_5_6_constants_and_live_rows(self) -> None:
        lock = mech_release.PREVIOUS_OFFICIAL_MECH_RELEASE
        self.assertEqual(lock.pack_id, "com.mw3remaster.mw5-mechs")
        self.assertEqual(lock.game_id, "mw3")
        self.assertEqual(lock.version, "1.5.6")
        self.assertEqual(lock.bucket, "core-critical-playtests")
        self.assertEqual(lock.filename, "mw3-remastered-models-1.5.6.mw3pack")
        self.assertEqual(
            lock.key,
            "packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        )
        self.assertEqual(lock.bytes, 1824115632)
        self.assertEqual(
            lock.sha256,
            "1c50cc1fbc5323df55c7625499dbe98bab8177cc3113da10318e58e27b103a12",
        )
        self.assertEqual(
            dict(lock.bundled_runtime_capabilities),
            {
                "prepared-mechs": 1,
                "mesh-payload": 7,
                "normal-map": 2,
                "surface-materials": 1,
                "pack-store-container": 1,
                "mech-headlights": 2,
            },
        )
        self.assertEqual(
            lock.protected_listing_json_row(),
            {
                "id": "com.mw3remaster.mw5-mechs",
                "file": "mw3-remastered-models-1.5.6.mw3pack",
                "name": "MW3 Remastered Models",
                "version": "1.5.6",
                "bytes": 1824115632,
                "sha256": "1c50cc1fbc5323df55c7625499dbe98bab8177cc3113da10318e58e27b103a12",
                "key": "packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
                "url": (
                    "https://playtest.corecritical.dev/"
                    "packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack"
                ),
                "category": "models",
                "description": "18 upgraded mechs with 87 headlights and the R4 Orion.",
                "install_note": (
                    "Includes 87 headlights across 18 mechs and the full R4 Orion torso, "
                    "collar and lowered hip guards. Use Mods & Packs to update. Enable "
                    "headlights in the launcher and press L in game with the default controls. "
                    "Requires a launcher with pack store support and a runtime with mech "
                    "headlights v2. Tested with 1.0.74-preview."
                ),
            },
        )
        self.assertEqual(
            lock.protected_listing_html_table_row(),
            '<tr data-category="models"><td>'
            '<a href="https://playtest.corecritical.dev/'
            'packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack">'
            "MW3 Remastered Models</a><br><small>Version 1.5.6 &middot; "
            "Includes 87 headlights across 18 mechs and the full R4 Orion torso, "
            "collar and lowered hip guards. Use Mods &amp; Packs to update. Enable "
            "headlights in the launcher and press L in game with the default controls. "
            "Requires a launcher with pack store support and a runtime with mech "
            "headlights v2. Tested with 1.0.74-preview.</small></td><td>1.82 GB</td></tr>",
        )
        self.assertEqual(
            lock.protected_listing_checksum_line(),
            "1c50cc1fbc5323df55c7625499dbe98bab8177cc3113da10318e58e27b103a12  "
            "packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack",
        )

    def test_exact_reviewed_1_5_7_upload_lock_and_rows(self) -> None:
        lock = mech_release.PROTECTED_MECH_RELEASE
        self.assertEqual(lock.pack_id, "com.mw3remaster.mw5-mechs")
        self.assertEqual(lock.game_id, "mw3")
        self.assertEqual(lock.version, "1.5.7")
        self.assertEqual(lock.name, "MW3 Remastered Models")
        self.assertEqual(lock.bucket, "core-critical-playtests")
        self.assertEqual(lock.release_prefix, "packs/2026-12-31-mechs-r1")
        self.assertEqual(lock.filename, "mw3-remastered-models-1.5.7.mw3pack")
        self.assertEqual(
            lock.key,
            "packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        )
        self.assertEqual(lock.bytes, 1824114650)
        self.assertEqual(
            lock.sha256,
            "5f408eda1b3cb20ba4343c4b035ccce827e8c58eeb502c97a766df2c7c1a113a",
        )
        self.assertEqual(lock.etag, "89bd10a60b897bcd1431236e2942848f-28")
        # The upload lock must not expose public catalog metadata fields.
        self.assertFalse(hasattr(lock, "catalog_origin"))
        self.assertFalse(hasattr(lock, "signed_catalog_url"))
        self.assertFalse(hasattr(lock, "bundled_runtime_capabilities"))

        expected_note = (
            "Includes 87 headlights across 18 mechs, the full R4 Orion torso, collar and "
            "lowered hip guards, and corrected Thor arm and barrel alignment. Use Mods & Packs "
            "to update. Enable headlights in the launcher and press L in game with the default "
            "controls. Requires Core Critical 1.0.79-preview or newer."
        )
        self.assertEqual(
            lock.protected_listing_json_row(),
            {
                "id": "com.mw3remaster.mw5-mechs",
                "file": "mw3-remastered-models-1.5.7.mw3pack",
                "name": "MW3 Remastered Models",
                "version": "1.5.7",
                "bytes": 1824114650,
                "sha256": "5f408eda1b3cb20ba4343c4b035ccce827e8c58eeb502c97a766df2c7c1a113a",
                "key": "packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
                "url": (
                    "https://playtest.corecritical.dev/"
                    "packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack"
                ),
                "category": "models",
                "description": (
                    "18 upgraded mechs with 87 headlights, the R4 Orion, and corrected Thor arm "
                    "and barrel alignment."
                ),
                "install_note": expected_note,
            },
        )
        self.assertEqual(
            lock.protected_listing_html_table_row(),
            '<tr data-category="models"><td>'
            '<a href="https://playtest.corecritical.dev/'
            'packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack">'
            "MW3 Remastered Models</a><br><small>Version 1.5.7 &middot; "
            f"{expected_note.replace('&', '&amp;')}</small></td><td>1.82 GB</td></tr>",
        )
        self.assertEqual(
            lock.protected_listing_checksum_line(),
            "5f408eda1b3cb20ba4343c4b035ccce827e8c58eeb502c97a766df2c7c1a113a  "
            "packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        )


class TestProtectedPublication(unittest.TestCase):
    def test_tampered_archive_performs_no_remote_write(self) -> None:
        client = FakeR2Client(
            bucket=mech_release.PROTECTED_MECH_RELEASE.bucket,
            initial_objects=_make_live_listings(),
        )
        with tempfile.TemporaryDirectory() as tmp:
            tampered_file = Path(tmp) / "mw3-remastered-models-1.5.7.mw3pack"
            tampered_file.write_bytes(b"tampered-not-1.5.7-archive")
            with self.assertRaises(mech_release.ReleaseVerificationError):
                mech_release.publish_protected_release(client, tampered_file)

        self.assertEqual(client.create_calls, [])
        self.assertEqual(client.upload_part_calls, [])
        self.assertEqual(client.complete_calls, [])
        self.assertEqual(client.put_calls, [])

    def test_valid_protected_release_uploads_multipart_verifies_and_promotes_listings(self) -> None:
        fixture_bytes = b"mw3-r4-fixture-store-" * 20  # 420 bytes -> 7 parts at 64 bytes/part
        fixture_lock = _make_fixture_lock(fixture_bytes)
        client = FakeR2Client(
            bucket=fixture_lock.bucket,
            initial_objects=_make_live_listings(),
            completed_etag=f'"{fixture_lock.etag}"',
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            mock.patch.object(mech_release, "MULTIPART_PART_SIZE", 64),
            tempfile.TemporaryDirectory() as tmp,
        ):
            source_file = Path(tmp) / fixture_lock.filename
            source_file.write_bytes(fixture_bytes)
            result = mech_release.publish_protected_release(client, source_file)

            self.assertEqual(client.objects[fixture_lock.key], fixture_bytes)
            self.assertEqual(len(client.upload_part_calls), 7)
            self.assertEqual(client.complete_calls[0]["IfNoneMatch"], "*")
            self.assertEqual(client.abort_calls, [])
            self.assertEqual(result.remote_verification.bytes, len(fixture_bytes))
            self.assertEqual(result.remote_verification.sha256, fixture_lock.sha256)
            self.assertEqual(result.remote_verification.etag, f'"{fixture_lock.etag}"')
            self.assertEqual(len(client.put_calls), 6)  # 3 files x 2 prefixes (R1, R2)

            for prefix in mech_release.ALLOWED_LISTING_PREFIXES:
                html_text = client.objects[f"{prefix}/index.html"].decode("utf-8")
                self.assertIn(fixture_lock.protected_listing_html_table_row(), html_text)
                self.assertIn("mw3-remastered-models-1.5.3.mw3pack", html_text)
                self.assertEqual(html_text.count("mw3-remastered-models-1.5.3.mw3pack"), 2)
                self.assertLess(
                    html_text.index(fixture_lock.filename),
                    html_text.index("mw3-remastered-models-1.5.3.mw3pack"),
                )

                packs_doc = json.loads(client.objects[f"{prefix}/packs.json"].decode("utf-8"))
                self.assertEqual(packs_doc["unrelated_meta"], {"preserved": True})
                self.assertEqual(len(packs_doc["packs"]), 4)
                self.assertEqual(packs_doc["packs"][0], fixture_lock.protected_listing_json_row())
                self.assertEqual(packs_doc["packs"][1]["version"], "1.5.3")
                self.assertEqual(packs_doc["packs"][2]["version"], "1.5.3")
                self.assertEqual(packs_doc["packs"][3]["id"], "com.mw3remaster.operation1-textures")

                sums_lines = client.objects[f"{prefix}/SHA256SUMS.txt"].decode("utf-8").splitlines()
                self.assertEqual(sums_lines[0], fixture_lock.protected_listing_checksum_line())
                self.assertEqual(
                    sums_lines[1],
                    f"{'1' * 64}  packs/2026-10-21-r1/mw3-remastered-models-1.5.3.mw3pack",
                )
                self.assertEqual(
                    sums_lines[2],
                    f"{'2' * 64}  packs/2026-10-21-r2/mw3-remastered-models-1.5.3.mw3pack",
                )
                self.assertEqual(
                    sums_lines[3],
                    f"{'a' * 64}  packs/2026-12-05-env-lighting-r1/operation1-textures-1.3.0.mw3pack",
                )

            # Re-running listing promotion is idempotent and performs no additional writes.
            prior_put_count = len(client.put_calls)
            _, second_results = mech_release.promote_protected_listings(client)
            self.assertEqual(len(client.put_calls), prior_put_count)
            for item in second_results:
                self.assertEqual(item.updated_keys, ())
                self.assertEqual(len(item.unchanged_keys), 3)

    def test_already_published_protected_listings_are_noop(self) -> None:
        fixture_bytes = b"already-published-fixture" * 4
        fixture_lock = _make_fixture_lock(fixture_bytes)
        client = FakeR2Client(
            bucket=fixture_lock.bucket,
            initial_objects={
                fixture_lock.key: fixture_bytes,
                **_make_live_listings(include_published_lock=fixture_lock),
            },
            initial_etags={fixture_lock.key: f'"{fixture_lock.etag}"'},
        )
        with mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock):
            _, results = mech_release.promote_protected_listings(client)
        self.assertEqual(client.put_calls, [])
        for item in results:
            self.assertEqual(item.updated_keys, ())
            self.assertEqual(len(item.unchanged_keys), 3)

    def test_conflicting_or_duplicate_rows_rejected_and_all_six_validated_first(self) -> None:
        fixture_bytes = b"conflict-check-fixture" * 4
        fixture_lock = _make_fixture_lock(fixture_bytes)
        base_listings = _make_live_listings(include_published_lock=fixture_lock)

        # Case 1: Correct 1.5.7 row AND conflicting 1.5.7 row in packs.json.
        bad_packs = json.loads(base_listings["packs/2026-10-21-r1/packs.json"].decode("utf-8"))
        conflict_row = dict(fixture_lock.protected_listing_json_row(), bytes=999)
        bad_packs["packs"].append(conflict_row)
        with self.assertRaises(mech_release.ReleaseVerificationError):
            mech_release._update_packs_json(json.dumps(bad_packs), fixture_lock)

        # Case 2: Duplicate exact 1.5.7 row in packs.json.
        dup_packs = json.loads(base_listings["packs/2026-10-21-r1/packs.json"].decode("utf-8"))
        dup_packs["packs"].append(fixture_lock.protected_listing_json_row())
        with self.assertRaises(mech_release.ReleaseVerificationError):
            mech_release._update_packs_json(json.dumps(dup_packs), fixture_lock)

        # Case 3: Correct 1.5.7 row AND conflicting 1.5.7 row in index.html.
        bad_html = base_listings["packs/2026-10-21-r1/index.html"].decode("utf-8").replace(
            "</tbody>",
            '<tr data-category="models"><td>'
            f'<a href="{fixture_lock.protected_site_url}">MW3 Remastered Models</a>'
            "<br><small>Version 1.5.7</small></td><td>9.99 GB</td></tr>\n</tbody>",
        )
        with self.assertRaises(mech_release.ReleaseVerificationError):
            mech_release._update_index_html(bad_html, fixture_lock)

        # Case 4: Correct 1.5.7 line AND conflicting line in 6th listing (R2 SHA256SUMS.txt)
        # must block ALL writes, even when the first 5 listings need updates.
        fresh_listings = _make_live_listings()
        r2_sums_key = "packs/2026-10-21-r2/SHA256SUMS.txt"
        fresh_listings[r2_sums_key] = (
            f"{fixture_lock.protected_listing_checksum_line()}\n"
            f"{'0' * 64}  {fixture_lock.key}\n"
            + fresh_listings[r2_sums_key].decode("utf-8")
        ).encode("utf-8")
        client = FakeR2Client(
            bucket=fixture_lock.bucket,
            initial_objects={fixture_lock.key: fixture_bytes, **fresh_listings},
            initial_etags={fixture_lock.key: f'"{fixture_lock.etag}"'},
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            self.assertRaises(mech_release.ReleaseVerificationError),
        ):
            mech_release.promote_protected_listings(client)
        self.assertEqual(client.put_calls, [])

    def test_remote_mismatch_blocks_all_listing_writes(self) -> None:
        fixture_bytes = b"valid-local-archive-bytes" * 4
        fixture_lock = _make_fixture_lock(fixture_bytes)
        client = FakeR2Client(
            bucket=fixture_lock.bucket,
            initial_objects=_make_live_listings(),
            completed_etag=f'"{fixture_lock.etag}"',
            corrupt_completed_bytes=b"corrupted-remote-bytes",
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            mock.patch.object(mech_release, "MULTIPART_PART_SIZE", 32),
            tempfile.TemporaryDirectory() as tmp,
        ):
            source_file = Path(tmp) / fixture_lock.filename
            source_file.write_bytes(fixture_bytes)
            with self.assertRaises(mech_release.ReleaseVerificationError):
                mech_release.publish_protected_release(client, source_file)

        self.assertEqual(client.put_calls, [])

    def test_remote_etag_mismatch_blocks_all_listing_writes(self) -> None:
        fixture_bytes = b"valid-local-archive-bytes" * 4
        fixture_lock = _make_fixture_lock(fixture_bytes)
        for bad_etag in ('"wrong-etag-28"', f'W/"{fixture_lock.etag}"'):
            client = FakeR2Client(
                bucket=fixture_lock.bucket,
                initial_objects=_make_live_listings(),
                completed_etag=bad_etag,
            )
            with (
                mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
                mock.patch.object(mech_release, "MULTIPART_PART_SIZE", 32),
                tempfile.TemporaryDirectory() as tmp,
            ):
                source_file = Path(tmp) / fixture_lock.filename
                source_file.write_bytes(fixture_bytes)
                with self.assertRaises(mech_release.ReleaseVerificationError):
                    mech_release.publish_protected_release(client, source_file)
            self.assertEqual(client.put_calls, [])

    def test_existing_key_never_overwritten_and_race_aborts_multipart(self) -> None:
        fixture_bytes = b"fixture-archive-body" * 4
        fixture_lock = _make_fixture_lock(fixture_bytes)

        # Case 1: Key already exists before upload starts.
        existing_client = FakeR2Client(
            bucket=fixture_lock.bucket,
            initial_objects={fixture_lock.key: b"original-immutable-bytes"},
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            tempfile.TemporaryDirectory() as tmp,
        ):
            source_file = Path(tmp) / fixture_lock.filename
            source_file.write_bytes(fixture_bytes)
            with self.assertRaises(mech_release.ExistingObjectError):
                mech_release.publish_mech_archive(existing_client, source_file)
        self.assertEqual(existing_client.create_calls, [])
        self.assertEqual(existing_client.objects[fixture_lock.key], b"original-immutable-bytes")

        # Case 2: Concurrent writer creates the key before complete_multipart_upload.
        race_client = FakeR2Client(
            bucket=fixture_lock.bucket,
            race_insert_before_complete=b"raced-existing-bytes",
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            mock.patch.object(mech_release, "MULTIPART_PART_SIZE", 32),
            tempfile.TemporaryDirectory() as tmp,
        ):
            source_file = Path(tmp) / fixture_lock.filename
            source_file.write_bytes(fixture_bytes)
            with self.assertRaises(FakeClientError):
                mech_release.publish_mech_archive(race_client, source_file)
        self.assertEqual(len(race_client.abort_calls), 1)
        self.assertEqual(race_client.objects[fixture_lock.key], b"raced-existing-bytes")

    def test_upload_part_failure_aborts_multipart_upload(self) -> None:
        fixture_bytes = b"part-failure-fixture" * 10
        fixture_lock = _make_fixture_lock(fixture_bytes)
        client = FakeR2Client(
            bucket=fixture_lock.bucket,
            fail_on_upload_part=2,
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            mock.patch.object(mech_release, "MULTIPART_PART_SIZE", 64),
            tempfile.TemporaryDirectory() as tmp,
        ):
            source_file = Path(tmp) / fixture_lock.filename
            source_file.write_bytes(fixture_bytes)
            with self.assertRaises(FakeClientError):
                mech_release.publish_mech_archive(client, source_file)

        self.assertEqual(len(client.abort_calls), 1)
        self.assertEqual(client.complete_calls, [])
        self.assertNotIn(fixture_lock.key, client.objects)

    def test_disallowed_listing_prefix_rejected_without_writes(self) -> None:
        fixture_bytes = b"valid-remote-bytes"
        fixture_lock = _make_fixture_lock(fixture_bytes)
        client = FakeR2Client(
            bucket=fixture_lock.bucket,
            initial_objects={fixture_lock.key: fixture_bytes, **_make_live_listings()},
            initial_etags={fixture_lock.key: f'"{fixture_lock.etag}"'},
        )
        with (
            mock.patch.object(mech_release, "PROTECTED_MECH_RELEASE", fixture_lock),
            self.assertRaises(mech_release.ReleaseVerificationError),
        ):
            mech_release.promote_protected_listings(
                client,
                listing_prefixes=("packs/2026-99-99-unapproved",),
            )
        self.assertEqual(client.put_calls, [])


class TestCatalogDeployGate(unittest.TestCase):
    def test_valid_seven_pack_catalog_passes(self) -> None:
        payload = {
            "sequence": 42,
            "issued_utc": "2026-12-23T00:00:00Z",
            "expires_utc": "2027-01-22T00:00:00Z",
            "packs": [
                *_make_unrelated_catalog_entries(),
                _make_official_catalog_entry(),
            ],
        }
        self.assertEqual(len(payload["packs"]), 7)
        envelope_text = _wrap_catalog_envelope(payload)
        with tempfile.TemporaryDirectory() as tmp:
            catalog_path = Path(tmp) / "catalog.json"
            catalog_path.write_text(envelope_text, encoding="utf-8")
            decoded = mech_release.verify_catalog_file(catalog_path)
            self.assertEqual(decoded["sequence"], 42)
            self.assertEqual(len(decoded["packs"]), 7)
            self.assertEqual(mech_release.main([str(catalog_path)]), 0)

    def test_missing_official_model_entry_or_envelope_fields_rejected(self) -> None:
        payload = {"sequence": 42, "packs": _make_unrelated_catalog_entries()}
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(_wrap_catalog_envelope(payload))

        valid_payload = base64.b64encode(
            json.dumps({"packs": [_make_official_catalog_entry()]}).encode("utf-8")
        ).decode("ascii")
        for missing_key in ("key_id", "signature"):
            env = {"key_id": "k1", "payload": valid_payload, "signature": "sig"}
            del env[missing_key]
            with self.assertRaises(mech_release.CatalogDriftError):
                mech_release.verify_catalog_envelope_text(json.dumps(env))

    def test_duplicate_or_case_aliased_official_id_rejected(self) -> None:
        duplicate_payload = {
            "packs": [_make_official_catalog_entry(), _make_official_catalog_entry()]
        }
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(_wrap_catalog_envelope(duplicate_payload))

        case_alias = _make_official_catalog_entry()
        case_alias["id"] = "Com.Mw3Remaster.Mw5-Mechs"
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(
                _wrap_catalog_envelope({"packs": [case_alias]})
            )

    def test_changed_model_fields_rejected(self) -> None:
        mutations = [
            lambda e: e.pop("minimum_runtime_version"),
            lambda e: e.__setitem__("minimum_runtime_version", "1.0.71"),
            lambda e: e.pop("installed_manifest_sha256s"),
            lambda e: e["installed_manifest_sha256s"].pop(),
            lambda e: e["installed_manifest_sha256s"].__setitem__(0, "0" * 64),
            lambda e: e.__setitem__("version", "1.5.5"),
            lambda e: e.__setitem__("game_id", "mw3-pm"),
            lambda e: e["archive"].__setitem__("bytes", e["archive"]["bytes"] - 1),
            lambda e: e["archive"].__setitem__("bytes", True),
            lambda e: e["archive"].__setitem__("sha256", "0" * 64),
            lambda e: e["archive"].__setitem__("filename", "mw3-remastered-models-1.5.5.mw3pack"),
            lambda e: e["archive"].__setitem__(
                "url",
                e["archive"]["url"].replace(CATALOG_HOST, "https://playtest.corecritical.dev"),
            ),
            lambda e: e["bundled_runtime_capabilities"].__setitem__("mech-headlights", 1),
            lambda e: e["bundled_runtime_capabilities"].__setitem__("mesh-payload", 6),
            lambda e: e["bundled_runtime_capabilities"].__setitem__("pack-store-container", True),
            lambda e: e["bundled_runtime_capabilities"].pop("normal-map"),
        ]
        for make_entry in (_make_official_catalog_entry, _make_previous_catalog_entry):
            for index, mutate in enumerate(mutations):
                entry = make_entry()
                mutate(entry)
                with (
                    self.subTest(version=make_entry()["version"], mutation=index),
                    self.assertRaises(mech_release.CatalogDriftError),
                ):
                    mech_release.verify_catalog_envelope_text(
                        _wrap_catalog_envelope({"packs": [entry]})
                    )

    def test_duplicate_and_case_aliased_json_keys_rejected(self) -> None:
        raw_payload = b'{"packs": [{"id": "com.mw3remaster.mw5-mechs", "ID": "other"}]}'
        envelope = json.dumps(
            {
                "key_id": "playtest-ed25519-1",
                "payload": base64.b64encode(raw_payload).decode("ascii"),
                "signature": "sig",
            }
        )
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(envelope)

        valid_payload = base64.b64encode(
            json.dumps({"packs": [_make_official_catalog_entry()]}).encode("utf-8")
        ).decode("ascii")
        dup_envelope = (
            f'{{"key_id": "k1", "signature": "s", '
            f'"payload": "{valid_payload}", "payload": "{valid_payload}"}}'
        )
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(dup_envelope)

    def test_unrelated_entry_reusing_official_archive_namespace_rejected(self) -> None:
        hijack_url = _make_unrelated_catalog_entries()[0]
        hijack_url["archive"]["url"] = (
            "https://core-critical-asset-catalog.jcblackwell84.workers.dev/"
            "packs/2026-12-23-mechs-r1/sneaky.mw3pack"
        )
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(
                _wrap_catalog_envelope({"packs": [_make_official_catalog_entry(), hijack_url]})
            )

        hijack_filename = _make_unrelated_catalog_entries()[0]
        hijack_filename["archive"]["filename"] = "mw3-remastered-models-1.5.5.mw3pack"
        with self.assertRaises(mech_release.CatalogDriftError):
            mech_release.verify_catalog_envelope_text(
                _wrap_catalog_envelope(
                    {"packs": [_make_official_catalog_entry(), hijack_filename]}
                )
            )

    def test_hand_over_accepts_whole_1_5_6_or_whole_1_5_7_entry_only(self) -> None:
        for make_entry in (_make_previous_catalog_entry, _make_official_catalog_entry):
            entry = make_entry()
            with self.subTest(accepted=entry["version"]):
                decoded = mech_release.verify_catalog_envelope_text(
                    _wrap_catalog_envelope({"packs": [entry]})
                )
                self.assertEqual(decoded["packs"], [entry])

        # No field may come from the other release.
        for make_entry, make_other in (
            (_make_previous_catalog_entry, _make_official_catalog_entry),
            (_make_official_catalog_entry, _make_previous_catalog_entry),
        ):
            for field in (
                "version",
                "minimum_runtime_version",
                "archive",
                "installed_manifest_sha256s",
                "bundled_runtime_capabilities",
            ):
                mixed = make_entry()
                mixed[field] = make_other()[field]
                with (
                    self.subTest(mixed=make_entry()["version"], field=field),
                    self.assertRaises(mech_release.CatalogDriftError),
                ):
                    mech_release.verify_catalog_envelope_text(
                        _wrap_catalog_envelope({"packs": [mixed]})
                    )

    def test_1_5_7_without_thor_visual_muzzle_rejected(self) -> None:
        # Launchers up to 1.0.77 lack this capability; without it they would be offered 1.5.7.
        entry = _make_official_catalog_entry()
        del entry["bundled_runtime_capabilities"]["thor-visual-muzzle"]
        with self.assertRaisesRegex(mech_release.CatalogDriftError, "thor-visual-muzzle"):
            mech_release.verify_catalog_envelope_text(_wrap_catalog_envelope({"packs": [entry]}))

    def test_unrelated_entry_reusing_either_release_archive_rejected(self) -> None:
        for make_entry in (_make_previous_catalog_entry, _make_official_catalog_entry):
            archive = make_entry()["archive"]
            release_folder = archive["url"].rsplit("/", 1)[0]
            for field, value in (
                ("url", f"{release_folder}/sneaky.mw3pack"),
                ("sha256", archive["sha256"]),
            ):
                hijack = _make_unrelated_catalog_entries()[0]
                hijack["archive"][field] = value
                with (
                    self.subTest(version=make_entry()["version"], field=field),
                    self.assertRaises(mech_release.CatalogDriftError),
                ):
                    mech_release.verify_catalog_envelope_text(
                        _wrap_catalog_envelope(
                            {"packs": [_make_official_catalog_entry(), hijack]}
                        )
                    )

    def test_cli_returns_nonzero_when_catalog_missing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "does-not-exist.json"
            self.assertEqual(mech_release.main([str(missing)]), 1)


if __name__ == "__main__":
    unittest.main()
