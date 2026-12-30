"""Synthetic storage-retention fixtures. No Cloudflare or archive service calls."""
from __future__ import annotations

import datetime as dt
import hashlib
import io
import json
import sys
import unittest
from pathlib import Path

SERVICE_DIR = str(Path(__file__).resolve().parent)
if SERVICE_DIR not in sys.path:
    sys.path.insert(0, SERVICE_DIR)

import release_retention as policy
import retention_listings as listings

NOW = dt.datetime(2026, 12, 30, tzinfo=dt.timezone.utc)
SHA = "a" * 64
ETAG = "1" * 32


def obj(key, size=10):
    return policy.ObjectIdentity(key, size, ETAG, NOW.isoformat())


def pack(version, key, sequence=1):
    return policy.Artifact(key, 10, SHA, ("pack", "texture"), version, "pack", sequence)


def runtime(version, key, role="payload"):
    return policy.Artifact(key, 10, SHA, ("release", "corecritical", "windows", "x64"),
                           version, role, 1)


def cat(name, artifacts, days=1):
    return policy.Catalog(name, 1, NOW + dt.timedelta(days=days), tuple(artifacts))


class RetentionPolicyTests(unittest.TestCase):
    def test_newest_asset_and_two_distinct_runtime_versions(self):
        latest = pack((1, 10, 0), "packs/new/texture.mw3pack", 3)
        previous = pack((1, 9, 0), "packs/old/texture.mw3pack", 2)
        archived = pack((1, 9, 0), "packs/old-store/texture.mw3pack", 2)
        release_now = runtime((1, 0, 76), "online-updates/launcher/1.0.76/1.0.76.zip")
        release_previous = runtime((1, 0, 75), "online-updates/launcher/1.0.75/1.0.75.zip")
        release_old = runtime((1, 0, 74), "online-updates/launcher/1.0.74/1.0.74.zip")
        entries = [latest, previous, archived, release_now, release_previous, release_old]
        inventory = [obj(item.key) for item in entries] + [obj("setup/README.html")]
        live = [cat("asset", [latest]), cat("launcher", [release_now])]
        history = [cat("valid", [previous, release_old]), cat("expired", [archived, release_previous], -1)]
        decision = policy.classify(inventory, live, history, [], [], NOW, True)
        self.assertEqual(decision.visible, {latest.key, release_now.key})
        self.assertIn(release_previous.key, decision.keep)
        self.assertIn(release_old.key, decision.keep)
        self.assertIn(previous.key, decision.keep)
        self.assertIn("setup/README.html", decision.keep)
        self.assertEqual({x.key for x in decision.archive}, {previous.key, archived.key})
        self.assertEqual({x.key for x in decision.retire}, {archived.key})
        unpinned = policy.classify(inventory, live, [cat("expired", [previous, archived,
                                    release_old, release_previous], -1)], [], [], NOW, True)
        self.assertEqual({x.key for x in unpinned.retire}, {previous.key, archived.key,
                                                           release_old.key})

    def test_missing_evidence_never_retires_anything(self):
        item = obj("packs/old/texture.mw3pack")
        result = policy.classify([item], [], [], [], [], NOW)
        self.assertEqual(result.keep, {item.key})
        self.assertFalse(result.archive or result.retire)

    def test_current_version_missing_or_conflicting_is_rejected(self):
        a = pack((1, 0, 0), "packs/old/x.mw3pack")
        b = pack((2, 0, 0), "packs/new/x.mw3pack")
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(b.key)], [cat("live", [a])], [], [], [], NOW, True)
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(a.key), obj(b.key)], [cat("live", [a])],
                            [cat("history", [b], -1)], [], [], NOW, True)

    def test_runtime_missing_second_version_retains_available_previous(self):
        current = runtime((1, 0, 76), "online-updates/launcher/1.0.76/1.0.76.zip")
        missing = runtime((1, 0, 75), "online-updates/launcher/1.0.75/1.0.75.zip")
        previous = runtime((1, 0, 74), "online-updates/launcher/1.0.74/1.0.74.zip")
        result = policy.classify([obj(current.key), obj(previous.key)], [cat("live", [current])],
                                 [cat("expired", [missing, previous], -1)],
                                 [], [], NOW, True)
        self.assertIn(previous.key, result.keep)

    def test_unknown_and_ambiguous_pack_encodings_are_not_deleted(self):
        a = pack((1, 0, 0), "packs/a/x.mw3pack")
        b = pack((1, 0, 0), "packs/b/x.mw3pack")
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(a.key), obj(b.key)], [cat("live", [a, b])],
                            [], [], [], NOW, True)

    def test_input_validation(self):
        for value in ('{"packs":[],"Packs":[]}', '{"v":NaN}'):
            with self.subTest(value=value), self.assertRaises(policy.RetentionError):
                policy.strict_json(value)
        for key in ("packs/../x.mw3pack", "packs//x.mw3pack", "packs/a/%2e.mw3pack"):
            with self.subTest(key=key), self.assertRaises(policy.RetentionError):
                policy.safe_key(key)
        self.assertEqual(policy.numeric_version("1.10.0-preview"), (1, 10, 0))
        with self.assertRaises(policy.RetentionError):
            policy.artifact_key("https://"+policy.UPDATE_HOST+"/launcher/1.0.76/1.0.76.zip",
                                "release", {})
        with self.assertRaises(policy.RetentionError):
            policy.catalog_from_payload("live", {
                "schema_version": 1, "channel": "playtest", "sequence": 1,
                "type": "corecritical-asset-pack-catalog-v1",
                "issued_utc": (NOW-dt.timedelta(days=2)).isoformat(),
                "expires_utc": (NOW-dt.timedelta(days=1)).isoformat(), "packs": []
            }, {}, NOW, True)

class FakeListingClient:
    def __init__(self, body):
        self.data = {f"{prefix}/{name}": value for prefix in policy.LISTING_PREFIXES
                     for name, value in body.items()}
        self.writes = 0
        self.fail_at = None

    def get_object(self, Bucket, Key):
        content = self.data[Key]
        return {"Body": io.BytesIO(content), "ETag": hashlib.md5(content).hexdigest(),
                "ContentType": "text/plain"}

    def put_object(self, Bucket, Key, Body, IfMatch, **metadata):
        self.writes += 1
        if self.writes == self.fail_at:
            raise RuntimeError("synthetic write failure")
        if hashlib.md5(self.data[Key]).hexdigest() != IfMatch:
            raise RuntimeError("synthetic precondition")
        self.data[Key] = Body


class ListingTests(unittest.TestCase):
    def setUp(self):
        old = runtime((1, 0, 75), "installers/old/setup-1.0.75.exe", "installer")
        new = runtime((1, 0, 76), "installers/new/setup-1.0.76.exe", "installer")
        active = runtime((1, 0, 76), "online-updates/new/1.0.76.zip")
        p = pack((1, 1, 0), "packs/current/p.mw3pack")
        self.artifacts = {x.key: x for x in (old, new, active, p)}
        self.old = old
        self.new = new
        self.decision = policy.classify([obj(x.key) for x in self.artifacts.values()],
                                        [cat("live", [active, p])], [], [old, new],
                                        [], NOW, True)
        def row(item):
            return {"key":item.key, "file":item.key.rsplit("/",1)[-1],
                    "bytes":item.size, "sha256":item.sha256}
        manifest = {"packs":[row(p)], "setup":[row(old),row(new)], "tools":[],
                    "unrelated":"guide"}
        rows = "".join(f'<tr data-category="setup"><td><a href="https://{policy.PROTECTED_HOST}/{i.key}">Install</a></td></tr>'
                       for i in (old, new))
        html = '<p id="pack-count">1 asset packs, 2 setup items, and 0 mod tools</p><table><tbody>'+rows+'</tbody></table><a href="https://playtest.corecritical.dev/setup/README.html">Guide</a>'
        sums = "".join(f"{x.sha256}  {x.key.rsplit('/',1)[-1]}\n" for x in (p,old,new))
        self.fixture = {"packs.json":json.dumps(manifest).encode(),
                        "index.html":html.encode(), "SHA256SUMS.txt":sums.encode()}

    def test_coherent_latest_only_update_and_idempotence(self):
        client = FakeListingClient(self.fixture)
        plan = listings.prepare_listings(client, self.decision, self.artifacts)
        self.assertEqual(client.writes, 0)
        receipt = listings.publish_listings(client, plan, lambda: None)
        self.assertEqual(len(receipt), 6)
        for data in client.data.values():
            self.assertNotIn(b"1.0.75", data)
        self.assertIn(b"Guide", client.data[policy.LISTING_PREFIXES[0]+"/index.html"])
        plan = listings.prepare_listings(client, self.decision, self.artifacts)
        writes = client.writes
        listings.publish_listings(client, plan, lambda: None)
        self.assertEqual(client.writes, writes)

    def test_partial_write_rolls_back_exact_previous_snapshots(self):
        client = FakeListingClient(self.fixture)
        before = client.data.copy()
        plan = listings.prepare_listings(client, self.decision, self.artifacts)
        client.fail_at = 3
        with self.assertRaises(policy.RetentionError):
            listings.publish_listings(client, plan, lambda: None)
        self.assertEqual(before, client.data)

    def test_concurrent_change_blocks_before_any_write(self):
        client = FakeListingClient(self.fixture)
        plan = listings.prepare_listings(client, self.decision, self.artifacts)
        key = policy.LISTING_PREFIXES[1]+"/index.html"
        client.data[key] += b"changed"
        with self.assertRaises(policy.RetentionError):
            listings.publish_listings(client, plan, lambda: None)
        self.assertEqual(client.writes, 0)


if __name__ == "__main__":
    unittest.main()
