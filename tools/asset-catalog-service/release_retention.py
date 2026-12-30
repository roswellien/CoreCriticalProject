"""Post-promotion playtest retention policy; no network writes in the policy layer."""

from __future__ import annotations

import base64
import dataclasses
import datetime as dt
import json
import re
import subprocess
from collections import defaultdict
from pathlib import Path
from typing import Any, Iterable, Mapping
from urllib.parse import urlsplit

BUCKET = "core-critical-playtests"
ROOT = Path(__file__).resolve().parents[2]
TRUST = ROOT / "tools/mw3-remaster-launcher/update-trust.json"
VERIFIER = ROOT / "tools/github/verify_discord_release_catalog.ps1"
ASSET_HOST = "core-critical-asset-catalog.jcblackwell84.workers.dev"
UPDATE_HOST = "core-critical-updates.jcblackwell84.workers.dev"
PROTECTED_HOST = "playtest.corecritical.dev"
LISTING_PREFIXES = ("packs/2026-10-21-r1", "packs/2026-10-21-r2")
LISTING_NAMES = ("packs.json", "SHA256SUMS.txt", "index.html")
HEX_SHA = re.compile(r"[0-9a-f]{64}")
VERSION = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-preview)?")
PACK_KEY = re.compile(r"packs/[A-Za-z0-9._-]+/[A-Za-z0-9._-]+\.mw3pack")
RELEASE_PREFIXES = ("installers/", "updates/", "online-updates/")


class RetentionError(RuntimeError):
    """Evidence is incomplete or inconsistent; the caller must defer mutation."""


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RetentionError(message)


def strict_json(raw: bytes | str) -> Any:
    def unique(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        result = {}
        for key, value in pairs:
            require(key.casefold() not in {item.casefold() for item in result},
                    "Duplicate or case-aliased JSON key")
            result[key] = value
        return result

    def invalid_constant(value: str) -> None:
        raise RetentionError("Nonfinite JSON value")

    try:
        return json.loads(raw, object_pairs_hook=unique, parse_constant=invalid_constant)
    except (ValueError, UnicodeError, RecursionError) as exc:
        raise RetentionError("Invalid JSON evidence") from exc


def safe_key(value: object) -> str:
    require(isinstance(value, str) and bool(value), "Invalid object key")
    assert isinstance(value, str)
    require(len(value) <= 900 and all(
        re.fullmatch(r"[A-Za-z0-9._-]+", part) and part not in (".", "..")
        for part in value.split("/")
    ), "Unsafe object key")
    return value


def numeric_version(value: object) -> tuple[int, int, int]:
    require(isinstance(value, str), "Invalid version")
    match = VERSION.fullmatch(str(value))
    require(match is not None, "Unrecognized version")
    assert match is not None
    return tuple(int(part) for part in match.groups())


def timestamp(value: object) -> dt.datetime:
    require(isinstance(value, str), "Invalid catalog timestamp")
    try:
        result = dt.datetime.fromisoformat(str(value).replace("Z", "+00:00"))
    except ValueError as exc:
        raise RetentionError("Invalid catalog timestamp") from exc
    require(result.tzinfo is not None, "Catalog timestamp lacks timezone")
    return result.astimezone(dt.timezone.utc)


def digest(value: object) -> str:
    require(isinstance(value, str) and bool(HEX_SHA.fullmatch(value)),
            "Invalid SHA-256 evidence")
    return str(value)


def positive_integer(value: object, name: str) -> int:
    require(type(value) is int and value > 0, f"Invalid {name}")
    return int(value)


@dataclasses.dataclass(frozen=True)
class ObjectIdentity:
    key: str
    size: int
    etag: str
    modified: str

    def __post_init__(self) -> None:
        require(type(self.size) is int and self.size >= 0, "Invalid inventory size")
        # R2 UI creates zero-byte directory markers. Preserve them as inventory
        # evidence, but never accept them as an artifact or mutation target.
        if self.size == 0 and self.key.endswith("/"):
            safe_key(self.key[:-1])
        else:
            safe_key(self.key)
        require(bool(re.fullmatch(r"[A-Fa-f0-9]{32}(?:-[0-9]+)?", self.etag)),
                "Invalid inventory ETag")
        timestamp(self.modified)


@dataclasses.dataclass(frozen=True)
class Artifact:
    key: str
    size: int
    sha256: str
    family: tuple[str, ...]
    version: tuple[int, int, int]
    role: str
    sequence: int

    def __post_init__(self) -> None:
        safe_key(self.key)
        positive_integer(self.size, "artifact byte count")
        digest(self.sha256)
        require(len(self.family) in (2, 4) and self.family[0] in ("pack", "release"),
                "Unsupported artifact family")
        require(len(self.family) == (2 if self.family[0] == "pack" else 4),
                "Incomplete artifact family")
        require(all(re.fullmatch(r"[A-Za-z0-9._-]+", part) for part in self.family),
                "Invalid family identifier")
        require(self.role in ("pack", "metadata", "payload", "installer", "manual",
                              "instructions", "checksums"), "Invalid artifact role")
        if self.family[0] == "pack":
            require(bool(PACK_KEY.fullmatch(self.key)) and self.role == "pack",
                    "Pack key or role is not canonical")
        else:
            require(self.key.startswith(RELEASE_PREFIXES) and self.role != "pack",
                    "Release key or role is not canonical")
        require(len(self.version) == 3 and all(type(n) is int and n >= 0 for n in self.version),
                "Invalid artifact version")
        positive_integer(self.sequence, "publication sequence")


@dataclasses.dataclass(frozen=True)
class Catalog:
    name: str
    sequence: int
    expires: dt.datetime
    artifacts: tuple[Artifact, ...]


def verified_payload(envelope: bytes, trust: Path = TRUST) -> dict[str, Any]:
    parsed = strict_json(envelope)
    require(isinstance(parsed, dict) and set(parsed) == {"key_id", "payload", "signature"},
            "Malformed catalog envelope")
    require(all(isinstance(value, str) and value for value in parsed.values()),
            "Malformed catalog envelope fields")
    try:
        payload = base64.b64decode(parsed["payload"], validate=True)
        base64.b64decode(parsed["signature"], validate=True)
        require(len(payload) <= 1048576, "Catalog payload too large")
        result = subprocess.run(
            ["pwsh", "-NoProfile", "-NonInteractive", "-File", str(VERIFIER),
             "-Trust", str(trust)], input=envelope, capture_output=True,
            check=True, timeout=30,
        )
        # Decode the exact signed bytes, not PowerShell's text rendition.
        document = strict_json(payload)
        require(strict_json(result.stdout) == document, "Verifier payload mismatch")
    except (OSError, subprocess.SubprocessError, ValueError) as exc:
        raise RetentionError("Catalog signature verification failed") from exc
    require(isinstance(document, dict), "Invalid signed catalog payload")
    return document


def artifact_key(url: str, family: str, route_map: Mapping[str, str]) -> str:
    require(isinstance(url, str), "Invalid artifact URL")
    parts = urlsplit(url)
    require(parts.scheme == "https" and not parts.query and not parts.fragment
            and not parts.username and not parts.password and "%" not in parts.path,
            "Unexpected artifact URL")
    if family == "pack":
        require(parts.netloc in (ASSET_HOST, PROTECTED_HOST), "Unrecognized pack host")
        key = safe_key(parts.path.removeprefix("/"))
        require(bool(PACK_KEY.fullmatch(key)), "Invalid pack URL")
        return key
    require(parts.netloc == UPDATE_HOST and url in route_map,
            "Release URL lacks reviewed origin mapping")
    key = safe_key(route_map[url])
    require(key.startswith("online-updates/") and key.rsplit("/", 1)[-1] ==
            parts.path.rsplit("/", 1)[-1], "Unexpected release mapping")
    return key


def catalog_from_payload(name: str, document: Mapping[str, Any],
                         route_map: Mapping[str, str], now: dt.datetime,
                         live: bool) -> Catalog:
    require(document.get("schema_version") == 1 and document.get("channel") == "playtest",
            "Unsupported catalog schema or channel")
    sequence = positive_integer(document.get("sequence"), "catalog sequence")
    issued = timestamp(document.get("issued_utc"))
    expires = timestamp(document.get("expires_utc"))
    require(issued < expires and expires - issued <= dt.timedelta(days=31)
            and issued <= now + dt.timedelta(minutes=5), "Invalid catalog lifetime")
    require(not live or expires > now, "Live catalog expired")
    artifacts = []
    is_pack = document.get("type") == "corecritical-asset-pack-catalog-v1"
    # Catalog type is checked against the actual published schema below.
    if is_pack:
        rows = document.get("packs")
    elif document.get("type") == "corecritical-release-catalog-v1":
        rows = document.get("releases")
    else:
        raise RetentionError("Unsupported signed catalog type")
    require(isinstance(rows, list) and bool(rows), "Catalog has no entries")
    families = set()
    for row in rows:
        require(isinstance(row, dict), "Malformed catalog entry")
        if is_pack:
            family = ("pack", row["id"])
            roles = (("pack", row["archive"]),)
            version = numeric_version(row["version"])
            release_sequence = sequence
        else:
            require(row.get("status") == "promoted", "Unpromoted release in catalog")
            family = ("release", row["product_id"], row["os"], row["architecture"])
            roles = (("metadata", row["metadata"]), ("payload", row["payload"]))
            version = numeric_version(row["version"])
            release_sequence = positive_integer(row["sequence"], "release sequence")
            require(not row.get("dependencies"), "Unresolved release dependencies")
        require(family not in families, "Duplicate catalog product or pack")
        families.add(family)
        for role, item in roles:
            require(isinstance(item, dict), "Malformed signed artifact")
            key = artifact_key(item["url"], family[0], route_map)
            require(item["filename"] == key.rsplit("/", 1)[-1],
                    "Mismatched signed artifact filename")
            artifacts.append(Artifact(key, positive_integer(item["bytes"], "artifact size"),
                                      digest(item["sha256"]), family, version, role,
                                      release_sequence))
    return Catalog(name, sequence, expires, tuple(artifacts))


@dataclasses.dataclass(frozen=True)
class Decision:
    visible: frozenset[str]
    hide: frozenset[str]
    keep: frozenset[str]
    archive: tuple[ObjectIdentity, ...]
    retire: tuple[ObjectIdentity, ...]
    kept_bytes: int
    total_bytes: int
    reason: str


def classify(inventory: Iterable[ObjectIdentity], live: Iterable[Catalog],
             history: Iterable[Catalog], receipts: Iterable[Artifact],
             pinned: Iterable[str], now: dt.datetime,
             evidence_complete: bool = False,
             canonical_pack_keys: Iterable[str] = ()) -> Decision:
    """A read-only decision. Unknown objects never become deletion candidates."""
    objects = {}
    for item in inventory:
        require(item.key not in objects, "Duplicate inventory object")
        objects[item.key] = item
    total = sum(item.size for item in objects.values())
    live = tuple(live)
    history = tuple(history)
    receipts = tuple(receipts)
    canonical = {safe_key(key) for key in canonical_pack_keys}
    if not evidence_complete or not live:
        return Decision(frozenset(), frozenset(), frozenset(objects), (), (), total, total,
                        "Incomplete publication evidence; all objects retained")
    require(all(catalog.expires > now for catalog in live), "Expired live catalog")
    protected = {safe_key(key) for key in pinned}
    active = set()
    records: dict[str, Artifact] = {}
    for catalog in (*history, *live):
        if catalog.expires > now:
            protected.update(item.key for item in catalog.artifacts)
        if catalog in live:
            active.update(item.key for item in catalog.artifacts)
    for item in (*receipts, *(item for catalog in (*history, *live)
                              for item in catalog.artifacts)):
        old = records.get(item.key)
        # Re-signing a catalog can change sequence without changing the archive.
        if old:
            require((old.family, old.version, old.role, old.size, old.sha256) ==
                    (item.family, item.version, item.role, item.size, item.sha256),
                    "Conflicting immutable artifact identity")
            if old.sequence >= item.sequence:
                continue
        records[item.key] = item
    require(all(key in objects for key in active), "Current promoted artifact missing")
    for key, item in records.items():
        if key in objects:
            require(objects[key].size == item.size, "Artifact size differs from inventory")

    grouped: dict[tuple[str, ...], list[Artifact]] = defaultdict(list)
    for item in records.values():
        grouped[item.family].append(item)
    visible: set[str] = set()
    hide: set[str] = set()
    keep = protected | (set(objects) - set(records))
    for family, items in grouped.items():
        current = [item for item in items if item.key in active]
        if current:
            selected_version = max(item.version for item in current)
            require(all(item.version == selected_version for item in current),
                    "Conflicting current version evidence")
            require(not any(item.version > selected_version for item in items),
                    "Unresolved newer promotion evidence")
        else:
            # Optional manually promoted packs are identified by explicit publication
            # receipts. A historical signed catalog alone never makes a pack current.
            promoted = [item for item in items if item in receipts]
            if not promoted:
                keep.update(item.key for item in items)
                continue
            selected_version = max(item.version for item in promoted)
            current = [item for item in promoted if item.version == selected_version]
            if family[0] == "pack" and len(current) > 1:
                chosen = [item for item in current if item.key in canonical]
                require(len(chosen) == 1, "Ambiguous manually promoted pack encoding")
                current = chosen
        require(all(item.key in objects for item in current), "Selected artifact missing")
        versions = sorted({item.version for item in items if item.key in objects}, reverse=True)
        if family[0] == "pack":
            require(len(current) == 1, "Ambiguous canonical pack encoding")
            visible.add(current[0].key)
            hide.update(item.key for item in items if item.key != current[0].key)
            keep.add(current[0].key)
        else:
            # Keep every artifact role for the newest and previous version, including
            # the signed payload and its manual/setup companions.
            visible.update(item.key for item in items if item.version == selected_version)
            hide.update(item.key for item in items if item.version != selected_version)
            retained_versions = set(versions[:2])
            keep.update(item.key for item in items if item.version in retained_versions)
    archive = tuple(objects[key] for key, item in sorted(records.items())
                    if key in objects and item.family[0] == "pack" and key in hide)
    retire = tuple(objects[key] for key in sorted(set(objects) - keep))
    return Decision(frozenset(visible), frozenset(hide), frozenset(keep), archive, retire,
                    sum(item.size for key, item in objects.items() if key in keep),
                    total, "Complete evidence; removal still requires archive and apply guards")
