"""Maintainer-only post-promotion retention driver.

Default is read-only. Mutating use requires a scoped S3-compatible credential,
the shared publication lock, a successful conditional capability probe, and
explicitly configured publisher coordination. No token is provisioned here.
"""
from __future__ import annotations

import argparse
import dataclasses
import datetime as dt
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any, Mapping

import release_retention as policy
import retention_listings as listings
import retention_storage as storage

LIVE_URLS = {
    "launcher": f"https://{policy.UPDATE_HOST}/channels/playtest/catalog.json",
    "native": f"https://{policy.UPDATE_HOST}/channels/playtest/mw3-re/catalog.json",
    "asset": f"https://{policy.ASSET_HOST}/channels/playtest/catalog.json",
}
ARCHIVED_CATALOG = re.compile(
    r"(?:asset-pack-updates|online-updates)/catalogs/playtest/(?:mw3-re/)?[0-9]+\.json")
PIN_FILE = Path(__file__).with_name("approved-packs.json")


class CatalogNotFound(policy.RetentionError):
    pass


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def bounded_https(url: str, headers: Mapping[str, str] | None = None) -> bytes:
    """Only called with fixed observed service URLs; redirects never receive credentials."""
    request = urllib.request.Request(url, headers={"Cache-Control":"no-cache",
                                     "User-Agent":"CoreCritical-retention/1",
                                     **(headers or {})})
    try:
        with urllib.request.build_opener(NoRedirect()).open(request, timeout=30) as response:
            data = response.read(4 * 1024 * 1024 + 1)
            policy.require(response.status == 200 and len(data) <= 4 * 1024 * 1024,
                           "Unexpected metadata response")
            return data
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            raise CatalogNotFound("Catalog or protected listing not found") from exc
        raise policy.RetentionError("Catalog or protected listing read unavailable") from exc
    except (OSError, urllib.error.URLError) as exc:
        raise policy.RetentionError("Catalog or protected listing read unavailable") from exc


@dataclasses.dataclass
class Evidence:
    decision: policy.Decision
    artifacts: dict[str, policy.Artifact]
    snapshots: dict[str, dict[str, bytes]]


class EvidenceReader:
    def __init__(self, client: Any, configuration: dict[str, Any]):
        self.client = client
        self.configuration = configuration
        self.cache: dict[tuple[str, str], dict[str, Any]] = {}

    def verified(self, name: str, contents: bytes) -> dict[str, Any]:
        import hashlib
        key = (name, hashlib.sha256(contents).hexdigest())
        if key not in self.cache:
            self.cache[key] = policy.verified_payload(contents)
        return self.cache[key]

    def bundle_receipt_valid(self, live: list[policy.Catalog]) -> bool:
        """Accept a retired separate route only on matching reviewed release evidence.

        The maintainer must record the packaged configuration after inspecting the
        corresponding signed release. A source-tree config or HTTP 404 alone
        is insufficient. Archived envelopes are still checked separately.
        """
        receipt = self.configuration.get("bundled_native_receipt")
        if not isinstance(receipt, dict):
            return False
        launcher = next((item for item in live if item.name == "launcher"), None)
        if launcher is None or receipt.get("catalog_sequence") != launcher.sequence:
            return False
        payloads = [item for item in launcher.artifacts
                    if item.family == ("release", "corecritical", "windows", "x64")
                    and item.role == "payload"]
        if len(payloads) != 1 or receipt.get("launcher_payload_sha256") != payloads[0].sha256:
            return False
        config = receipt.get("verified_packaged_online_updates")
        return (isinstance(config, dict) and config.get("schema_version") == 1
                and config.get("catalog_url") == LIVE_URLS["launcher"]
                and config.get("channel") == "playtest"
                and "mw3_re_catalog_url" not in config
                and receipt.get("packaged_config_verified") is True)
    def read(self) -> Evidence:
        now = dt.datetime.now(dt.timezone.utc)
        objects = storage.inventory(self.client)
        identities = {item.key: item for item in objects}
        policy.require(len(identities) == len(objects), "Duplicate R2 inventory key")
        routes = self.configuration["routes"]
        live = []
        history = []
        missing_live = []
        for name, url in LIVE_URLS.items():
            try:
                doc = self.verified(name, bounded_https(url))
                catalog = policy.catalog_from_payload(name, doc, routes, now, True)
                policy.require(all((item.family[0] == "pack") == (name == "asset")
                                   for item in catalog.artifacts), "Catalog family mismatch")
                live.append(catalog)
            except CatalogNotFound:
                if name != "native" or not self.bundle_receipt_valid(live):
                    missing_live.append(name)
            except policy.RetentionError:
                missing_live.append(name)
        policy.require(not missing_live, "Unverified required live catalog: "
                       + ", ".join(missing_live))
        for key, info in identities.items():
            if not key.startswith(("asset-pack-updates/catalogs/", "online-updates/catalogs/")):
                continue
            if not ARCHIVED_CATALOG.fullmatch(key):
                # Mutable current catalog name is already verified through public delivery.
                policy.require(key in ("online-updates/catalogs/playtest/catalog.json",
                                       "online-updates/catalogs/playtest/mw3-re/catalog.json",
                                       "asset-pack-updates/catalogs/playtest/catalog.json"),
                               "Unrecognized catalog archive path")
                continue
            body, etag = storage.read_object(self.client, key)
            policy.require(etag.strip('"') == info.etag and len(body) == info.size,
                           "Catalog changed since inventory")
            doc = self.verified(key, body)
            # An expired catalog may lack old route mappings once old files have
            # already gone; it cannot supply new deletion candidates in that case.
            try:
                history.append(policy.catalog_from_payload(key, doc, routes, now, False))
            except policy.RetentionError:
                if policy.timestamp(doc.get("expires_utc")) > now:
                    raise
        snapshots = {}
        protected = set(self.configuration.get("rollback_keys", []))
        for prefix in policy.LISTING_PREFIXES:
            data = {name:listings.snapshot(self.client, f"{prefix}/{name}").body
                    for name in policy.LISTING_NAMES}
            snapshots[prefix] = data
            protected.update(listings.links(data["index.html"].decode("utf-8")))
            manifest = policy.strict_json(data["packs.json"])
            for section in ("packs", "setup", "tools", "unavailable_packs"):
                for row in manifest.get(section, []):
                    protected.add(policy.safe_key(row["key"]))
            # Basename-only checksums can be ambiguous; pin all exact matching
            # inventory names until the listing updater has safely reconciled them.
            for line in data["SHA256SUMS.txt"].decode("utf-8").splitlines():
                parts = line.strip().split(None, 1)
                if len(parts) == 2:
                    name = parts[1].lstrip("*")
                    protected.update(key for key in identities
                                     if key == name or key.rsplit("/",1)[-1] == name)

        # Reviewed promotion receipts classify manual setup and optional packs
        # that the online signed catalog does not represent. Exact origin identity
        # must still match; unchecked JSON or filename inference is insufficient.
        pins = policy.strict_json(PIN_FILE.read_bytes())
        receipts = []
        for row in self.configuration["artifacts"]:
            item = policy.Artifact(
                policy.safe_key(row["key"]), policy.positive_integer(row["bytes"], "receipt size"),
                policy.digest(row["sha256"]), tuple(row["family"]),
                policy.numeric_version(row["version"]), row["role"],
                policy.positive_integer(row["sequence"], "receipt sequence"),
            )
            existing = identities.get(item.key)
            if existing:
                policy.require((existing.size, existing.etag, policy.timestamp(existing.modified)) ==
                               (item.size, row["etag"], policy.timestamp(row["modified"])),
                               "Publication receipt differs from origin identity")
            if item.family[0] == "pack":
                policy.require(pins.get(item.key) == [item.size, row["etag"]],
                               "Optional pack lacks reviewed exact identity")
            receipts.append(item)
        artifacts = {}
        for item in (*receipts, *(item for catalog in (*history, *live)
                                  for item in catalog.artifacts)):
            previous = artifacts.get(item.key)
            if previous is None or item.sequence > previous.sequence:
                artifacts[item.key] = item
        decision = policy.classify(objects, live, history, receipts, protected, now, True)
        return Evidence(decision, artifacts, snapshots)


def served_listing_readback(client: Any) -> None:
    client_id = os.environ.get("CORECRITICAL_PLAYTEST_ACCESS_CLIENT_ID")
    secret = os.environ.get("CORECRITICAL_PLAYTEST_ACCESS_CLIENT_SECRET")
    policy.require(bool(client_id and secret), "Authorized protected listing readback unavailable")
    headers = {"CF-Access-Client-Id": client_id, "CF-Access-Client-Secret": secret}
    for prefix in policy.LISTING_PREFIXES:
        for name in policy.LISTING_NAMES:
            key = f"{prefix}/{name}"
            origin = listings.snapshot(client, key)
            served = bounded_https(f"https://{policy.PROTECTED_HOST}/{key}", headers)
            policy.require(served == origin.body, "Protected listing differs from verified origin")


def verify_visible(evidence: Evidence) -> None:
    for files in evidence.snapshots.values():
        document = policy.strict_json(files["packs.json"])
        rows = [item for section in ("packs", "setup") for item in document[section]]
        known = {item["key"] for item in rows}
        should_show = {key for key in evidence.decision.visible
                       if evidence.artifacts[key].role in ("pack", "installer", "manual")}
        policy.require(should_show <= known, "Promoted download missing from listing")
        for key in should_show:
            matches = [row for row in rows if row["key"] == key]
            item = evidence.artifacts[key]
            policy.require(len(matches) == 1 and matches[0]["bytes"] == item.size
                           and matches[0]["sha256"] == item.sha256,
                           "Promoted listing metadata conflicts with approved evidence")
            checksums = files["SHA256SUMS.txt"].decode("utf-8").splitlines()
            names = (key, key.rsplit("/", 1)[-1])
            policy.require(any(line.strip().split(None, 1) ==
                               [item.sha256, name] for name in names for line in checksums),
                           "Promoted checksum missing")
        policy.require(should_show <= set(listings.links(files["index.html"].decode())),
                       "Promoted HTML download missing")
        policy.require(not (known & evidence.decision.hide), "Superseded manifest entry remains")
        policy.require(not (set(listings.links(files["index.html"].decode())) &
                            evidence.decision.hide), "Superseded HTML entry remains")


def report(evidence: Evidence) -> None:
    decision = evidence.decision
    print(json.dumps({"mode":"retention-plan", "total_bytes":decision.total_bytes,
                      "retained_bytes_before_additional_guards":decision.kept_bytes,
                      "archive":[dataclasses.asdict(x) for x in decision.archive],
                      "candidate_removals":[dataclasses.asdict(x) for x in decision.retire],
                      "reason":decision.reason}, indent=2))


def reconcile(client: Any, config: dict, assert_lock: Any) -> None:
    reader = EvidenceReader(client, config)
    before = reader.read()
    planned = listings.prepare_listings(client, before.decision, before.artifacts)
    listings.publish_listings(client, planned, assert_lock)
    current = reader.read()
    verify_visible(current)
    archive = storage.SshArchive(config["archive_host"], config["archive_root"],
                                 config.get("archive_indexes", []))
    for item in current.decision.archive:
        assert_lock()
        archive.ensure(client, item, current.artifacts[item.key])
    # Never prune if the authorized browser-equivalent served reads are unavailable.
    served_listing_readback(client)

    def refresh() -> policy.Decision:
        assert_lock()
        latest = reader.read()
        verify_visible(latest)
        served_listing_readback(client)
        return latest.decision

    current = reader.read()
    removed = storage.retire_objects(client, current.decision, current.artifacts, archive,
                                     refresh, assert_lock,
                                     config.get("recoverable_runtime_keys", []))
    after = reader.read()
    print(json.dumps({"mode":"applied", "removed":list(removed),
                      "before_bytes":before.decision.total_bytes,
                      "after_bytes":after.decision.total_bytes,
                      "reclaimed_bytes":before.decision.total_bytes-after.decision.total_bytes,
                      "remaining_candidates":len(after.decision.retire)}, indent=2))


def load_configuration(path: Path) -> dict:
    configuration = policy.strict_json(path.read_bytes())
    policy.require(isinstance(configuration, dict), "Configuration is not an object")
    required = {"schema_version", "endpoint", "routes", "artifacts",
                "archive_host", "archive_root", "all_publishers_coordinated"}
    optional = {"rollback_keys", "recoverable_runtime_keys", "bundled_native_receipt", "archive_indexes"}
    policy.require(required <= set(configuration) <= required | optional and
                   configuration["schema_version"] == 1, "Unknown configuration schema")
    policy.require(bool(re.fullmatch(r"https://[a-f0-9]{32}\.r2\.cloudflarestorage\.com",
                                    configuration["endpoint"])), "Unexpected R2 endpoint")
    policy.require(isinstance(configuration["routes"], dict) and
                   isinstance(configuration["artifacts"], list) and
                   type(configuration["all_publishers_coordinated"]) is bool,
                   "Invalid retention configuration fields")
    return configuration


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", type=Path, required=True,
                        help="Maintainer-supplied private publication evidence; no credentials")
    parser.add_argument("--apply", action="store_true",
                        help="Perform guarded reconciliation; default is read-only")
    parser.add_argument("--publish-command", nargs=argparse.REMAINDER,
                        help="Explicit maintainer argv for promotion under the shared lock")
    args = parser.parse_args(argv)
    try:
        configuration = load_configuration(args.config)
        policy.require(not args.publish_command or args.apply,
                       "Publishing command requires guarded apply")
        import boto3  # Maintainer's existing credential provider; no implicit installation.
        client = boto3.client("s3", endpoint_url=configuration["endpoint"], region_name="auto")
        if not args.apply:
            report(EvidenceReader(client, configuration).read())
            return 0
        policy.require(configuration["all_publishers_coordinated"],
                       "Not all publishers use the shared lock; apply disabled")
        # Must be demonstrably supported on this endpoint before touching live data.
        storage.probe_capability(client)
        with storage.PublisherLock(client).held() as assert_lock:
            if args.publish_command:
                # Maintainer chose the command explicitly; never evaluate catalog text.
                subprocess.run(args.publish_command, check=True)
                updated = load_configuration(args.config)
                for field in ("endpoint", "archive_host", "archive_root",
                              "all_publishers_coordinated"):
                    policy.require(updated[field] == configuration[field],
                                   "Publication changed retention authority")
                configuration = updated
            reconcile(client, configuration, assert_lock)
        return 0
    except policy.RetentionError as exc:
        print(f"Retention deferred: {exc}", file=sys.stderr)
        return 2
    except Exception as exc:
        # Do not print request headers/URLs, credentials, or raw subprocess errors.
        print(f"Retention deferred: {type(exc).__name__}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
