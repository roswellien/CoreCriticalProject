"""Coherent latest-only listing edits and conditional R2 publication."""

from __future__ import annotations

import dataclasses
import hashlib
import json
import re
from html.parser import HTMLParser
from typing import Any, Mapping
from urllib.parse import urlsplit

from release_retention import (BUCKET, LISTING_NAMES, LISTING_PREFIXES,
                               PROTECTED_HOST, Artifact, Decision, RetentionError,
                               require, safe_key, strict_json)


class Links(HTMLParser):
    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.keys: list[str] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        if tag.lower() != "a":
            return
        href = dict(attrs).get("href")
        if not href:
            return
        url = urlsplit(href)
        if url.netloc == PROTECTED_HOST and url.scheme == "https":
            require(not url.query and not url.fragment and "%" not in url.path,
                    "Noncanonical protected download link")
            self.keys.append(safe_key(url.path.removeprefix("/")))


def links(html: str) -> list[str]:
    parser = Links()
    parser.feed(html)
    return parser.keys


def latest_listing(files: Mapping[str, bytes], decision: Decision,
                   artifacts: Mapping[str, Artifact]) -> dict[str, bytes]:
    """Remove verified superseded rows only; preserve all unrelated material."""
    require(set(files) == set(LISTING_NAMES), "Incomplete listing snapshot")
    manifest = strict_json(files["packs.json"])
    require(isinstance(manifest, dict), "Malformed listing manifest")
    require(isinstance(manifest.get("packs"), list) and isinstance(manifest.get("setup"), list),
            "Missing listing arrays")
    stale: dict[str, Artifact] = {}
    for section in ("packs", "setup"):
        rows = manifest[section]
        preserved = []
        for row in rows:
            require(isinstance(row, dict), "Non-object listing row")
            key = safe_key(row.get("key"))
            if key not in decision.hide:
                preserved.append(row)
                continue
            item = artifacts.get(key)
            require(item is not None and row.get("sha256") == item.sha256 and
                    row.get("bytes") == item.size, "Stale listing row lacks exact evidence")
            require(key not in stale, "Duplicate superseded listing row")
            stale[key] = item
        manifest[section] = preserved
    if not stale:
        # Even if manifest is canonical, a stray old HTML/checksum entry is unsafe.
        require(not (set(links(files["index.html"].decode("utf-8"))) & decision.hide),
                "Historical link outside manifest")
        return dict(files)

    html = files["index.html"].decode("utf-8")
    removed_rows: set[str] = set()
    def row_replacer(match: re.Match[str]) -> str:
        row = match.group(0)
        keys = links(row)
        if not keys or keys[0] not in stale:
            return row
        key = keys[0]
        require(set(keys) == {key}, "Superseded HTML row contains another download")
        require(key not in removed_rows, "Duplicate superseded HTML row")
        removed_rows.add(key)
        return ""

    new_html = re.sub(r"<tr\b[^>]*>.*?</tr>", row_replacer, html,
                      flags=re.IGNORECASE | re.DOTALL)
    require(removed_rows == set(stale), "HTML and manifest disagree on stale rows")
    require(not (set(links(new_html)) & decision.hide), "Superseded HTML link remains")

    text = files["SHA256SUMS.txt"].decode("utf-8")
    preserved_lines = []
    removed_checksums: set[str] = set()
    retained_names = {item.key.rsplit("/", 1)[-1] for item in artifacts.values()
                      if item.key not in stale}
    # Unclassified downloads (guides and tools) can share a basename with
    # classified release files. Never remove their only checksum by guessing.
    retained_names.update(key.rsplit("/", 1)[-1] for key in links(new_html))
    for section in ("packs", "setup", "tools", "unavailable_packs"):
        for row in manifest.get(section, []):
            retained_names.add(safe_key(row["key"]).rsplit("/", 1)[-1])
    for line in text.splitlines(keepends=True):
        parts = line.strip().split(None, 1)
        if len(parts) != 2:
            preserved_lines.append(line)
            continue
        sha, filename = parts
        filename = filename.lstrip("*")
        matches = [item for item in stale.values() if filename == item.key or
                   (filename == item.key.rsplit("/", 1)[-1] and sha == item.sha256)]
        if not matches:
            preserved_lines.append(line)
            continue
        require(len(matches) == 1, "Ambiguous superseded checksum")
        item = matches[0]
        require(sha == item.sha256 and item.key not in removed_checksums,
                "Conflicting duplicate checksum")
        require(filename == item.key or filename not in retained_names,
                "Ambiguous checksum basename")
        removed_checksums.add(item.key)
    require(removed_checksums == set(stale), "Checksum manifest disagrees on stale objects")

    # Maintain static summary as well as the existing dynamic tab counts.
    count = re.search(r'(id="pack-count">)\d+ asset packs, \d+ setup items, and \d+ mod tools',
                      new_html)
    if count:
        setup_count = len(re.findall(r'<tr\b[^>]*data-category="setup"', new_html))
        pack_count = len(manifest["packs"])
        tool_count = len(manifest.get("tools", []))
        replacement = (count.group(1) + f"{pack_count} asset packs, "
                       f"{setup_count} setup items, and {tool_count} mod tools")
        new_html = new_html[:count.start()] + replacement + new_html[count.end():]
    return {"index.html": new_html.encode("utf-8"),
            "packs.json": (json.dumps(manifest, indent=2, ensure_ascii=False) + "\n").encode("utf-8"),
            "SHA256SUMS.txt": "".join(preserved_lines).encode("utf-8")}


def verify_latest_listing(files: Mapping[str, bytes], decision: Decision,
                          artifacts: Mapping[str, Artifact]) -> None:
    document = strict_json(files["packs.json"])
    rows = [item for section in ("packs", "setup") for item in document[section]]
    known = {item["key"] for item in rows}
    should_show = {key for key in decision.visible
                   if artifacts[key].role in ("pack", "installer", "manual")}
    require(should_show <= known, "Promoted download missing from listing")
    for key in should_show:
        matches = [row for row in rows if row["key"] == key]
        item = artifacts[key]
        require(len(matches) == 1 and matches[0]["bytes"] == item.size
                and matches[0]["sha256"] == item.sha256,
                "Promoted listing metadata conflicts with approved evidence")
        checksums = files["SHA256SUMS.txt"].decode("utf-8").splitlines()
        names = (key, key.rsplit("/", 1)[-1])
        require(any(line.strip().split(None, 1) == [item.sha256, name]
                    for name in names for line in checksums), "Promoted checksum missing")
    linked = set(links(files["index.html"].decode("utf-8")))
    require(should_show <= linked, "Promoted HTML download missing")
    require(not (known & decision.hide), "Superseded manifest entry remains")
    require(not (linked & decision.hide), "Superseded HTML entry remains")

@dataclasses.dataclass(frozen=True)
class Snapshot:
    key: str
    body: bytes
    etag: str
    metadata: dict[str, Any]


def snapshot(client: Any, key: str) -> Snapshot:
    response = client.get_object(Bucket=BUCKET, Key=key)
    etag = response.get("ETag")
    require(isinstance(etag, str) and bool(etag), "Listing ETag unavailable")
    stream = response["Body"]
    try:
        body = stream.read(4 * 1024 * 1024 + 1)
    finally:
        stream.close()
    require(len(body) <= 4 * 1024 * 1024, "Listing snapshot too large")
    metadata = {name: response[name] for name in (
        "ContentType", "CacheControl", "ContentDisposition", "ContentEncoding",
        "ContentLanguage", "Expires", "Metadata") if name in response}
    return Snapshot(key, body, etag, metadata)


def prepare_listings(client: Any, decision: Decision,
                     artifacts: Mapping[str, Artifact]) -> tuple[tuple[Snapshot, bytes], ...]:
    """Read all six before preparing a single conditional write."""
    old = {}
    for prefix in LISTING_PREFIXES:
        old[prefix] = {name: snapshot(client, f"{prefix}/{name}") for name in LISTING_NAMES}
    planned = []
    for prefix, files in old.items():
        updated = latest_listing({name: item.body for name, item in files.items()},
                                 decision, artifacts)
        verify_latest_listing(updated, decision, artifacts)
        for name, item in files.items():
            planned.append((item, updated[name]))
    require(all(planned[i][1] == planned[i + len(LISTING_NAMES)][1]
                for i in range(len(LISTING_NAMES))), "Listing snapshots disagree")
    return tuple(planned)


def publish_listings(client: Any, planned: tuple[tuple[Snapshot, bytes], ...],
                     assert_lock: Any) -> dict[str, str]:
    """Caller holds the shared publication lock; CAS guards each object independently."""
    require(len(planned) == 6, "Expected six listing objects")
    for old, _ in planned:
        assert_lock()
        current = snapshot(client, old.key)
        require(current.body == old.body and current.etag == old.etag,
                "Listing changed since preflight")
    applied: list[tuple[Snapshot, Snapshot]] = []
    try:
        for old, body in planned:
            if old.body == body:
                continue
            assert_lock()
            current = snapshot(client, old.key)
            require(current.etag == old.etag and current.body == old.body,
                    "Listing changed during publication")
            try:
                client.put_object(Bucket=BUCKET, Key=old.key, Body=body,
                                  IfMatch=old.etag, **old.metadata)
            except Exception:
                # A timeout may follow a committed write. Only roll back an exact
                # observed new body while under the same publication lock.
                assert_lock()
                observed = snapshot(client, old.key)
                if observed.body == body and observed.etag != old.etag:
                    applied.append((old, observed))
                raise
            observed = snapshot(client, old.key)
            require(observed.body == body, "Listing write readback mismatch")
            applied.append((old, observed))
        result = {}
        for old, body in planned:
            assert_lock()
            current = snapshot(client, old.key)
            require(current.body == body, "Final listing readback mismatch")
            result[old.key] = hashlib.sha256(body).hexdigest()
        return result
    except Exception as exc:
        conflicts = []
        for old, written in reversed(applied):
            try:
                assert_lock()
                current = snapshot(client, old.key)
                require(current.body == written.body and current.etag == written.etag,
                        "Concurrent listing change; cannot rollback safely")
                client.put_object(Bucket=BUCKET, Key=old.key, Body=old.body,
                                  IfMatch=written.etag, **old.metadata)
                require(snapshot(client, old.key).body == old.body, "Rollback readback mismatch")
            except Exception:
                conflicts.append(old.key)
        raise RetentionError("Listing update failed; deletion blocked"
                             + (f"; rollback needs repair: {conflicts}" if conflicts else "")) from exc
