"""Synthetic storage-retention fixtures. No Cloudflare or archive service calls."""
from __future__ import annotations

import contextlib
import dataclasses
import datetime as dt
import hashlib
import io
import json
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path

SERVICE_DIR = str(Path(__file__).resolve().parent)
if SERVICE_DIR not in sys.path:
    sys.path.insert(0, SERVICE_DIR)

import release_retention as policy
import retention_listings as listings
import retention_storage as storage
import reconcile_playtest as driver
import validate_asset_promotion as promotion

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
    def test_newest_asset_and_runtime_with_valid_older_references(self):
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
        self.assertNotIn(release_previous.key, decision.keep)
        self.assertIn(release_old.key, decision.keep)
        self.assertIn(previous.key, decision.keep)
        self.assertIn("setup/README.html", decision.keep)
        self.assertEqual({x.key for x in decision.archive},
                         {previous.key, archived.key, release_previous.key, release_old.key})
        self.assertEqual({x.key for x in decision.retire}, {archived.key, release_previous.key})
        unpinned = policy.classify(inventory, live, [cat("expired", [previous, archived,
                                    release_old, release_previous], -1)], [], [], NOW, True)
        self.assertEqual({x.key for x in unpinned.retire}, {previous.key, archived.key,
                                                           release_old.key, release_previous.key})

    def test_missing_evidence_never_retires_anything(self):
        previous = pack((1, 0, 0), "packs/old/texture.mw3pack")
        current = pack((2, 0, 0), "packs/new/texture.mw3pack")
        result = policy.classify([obj(previous.key),obj(current.key)],
                                 [cat("live",[current])], [cat("expired",[previous],-1)],
                                 [], [], NOW, evidence_complete=False)
        self.assertEqual(result.keep, {previous.key,current.key})
        self.assertFalse(result.archive or result.retire)

    def test_current_version_missing_or_conflicting_is_rejected(self):
        a = pack((1, 0, 0), "packs/old/x.mw3pack")
        b = pack((2, 0, 0), "packs/new/x.mw3pack")
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(b.key)], [cat("live", [a])], [], [], [], NOW, True)
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(a.key), obj(b.key)], [cat("live", [a])],
                            [cat("history", [b], -1)], [], [], NOW, True)

    def test_runtime_missing_previous_version_does_not_keep_older_unpinned_release(self):
        current = runtime((1, 0, 76), "online-updates/launcher/1.0.76/1.0.76.zip")
        missing = runtime((1, 0, 75), "online-updates/launcher/1.0.75/1.0.75.zip")
        previous = runtime((1, 0, 74), "online-updates/launcher/1.0.74/1.0.74.zip")
        result = policy.classify([obj(current.key), obj(previous.key)], [cat("live", [current])],
                                 [cat("expired", [missing, previous], -1)],
                                 [], [], NOW, True)
        self.assertIn(previous.key, {item.key for item in result.retire})
        self.assertIn(previous.key, {item.key for item in result.archive})

    def test_legacy_current_family_and_current_manual_roles_retained(self):
        active = runtime((1,0,76), "online-updates/current/1.0.76.zip")
        companion = runtime((1,0,76), "installers/current/setup.exe", "installer")
        legacy = dataclasses.replace(runtime((1,0,48), "online-updates/legacy/1.0.48.zip"),
                                     family=("release", "mw3", "windows", "x64"))
        old = runtime((1,0,75), "installers/old/setup.exe", "installer")
        result = policy.classify([obj(x.key) for x in (active, companion, legacy, old)],
                                 [cat("current", [active, legacy])], [],
                                 [companion, old], [], NOW, True)
        self.assertEqual(result.keep, {active.key, companion.key, legacy.key})
        self.assertEqual({x.key for x in result.retire}, {old.key})
        self.assertEqual({x.key for x in result.archive}, {old.key})

    def test_missing_current_release_companion_blocks_retention(self):
        active = runtime((1,0,76), "online-updates/current/1.0.76.zip")
        companion = runtime((1,0,76), "installers/current/setup.exe", "installer")
        old = runtime((1,0,75), "installers/old/setup.exe", "installer")
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(active.key), obj(old.key)], [cat("live", [active])],
                            [], [companion, old], [], NOW, True)

    def test_unknown_and_ambiguous_pack_encodings_are_not_deleted(self):
        a = pack((1, 0, 0), "packs/a/x.mw3pack")
        b = pack((1, 0, 0), "packs/b/x.mw3pack")
        with self.assertRaises(policy.RetentionError):
            policy.classify([obj(a.key), obj(b.key)], [cat("live", [a, b])],
                            [], [], [], NOW, True)

    def test_manual_same_version_encoding_uses_explicit_reviewed_selection(self):
        a = pack((1,0,0), "packs/old-encoding/x.mw3pack")
        b = pack((1,0,0), "packs/new-encoding/x.mw3pack")
        current = runtime((1,0,76), "online-updates/current/1.0.76.zip")
        inventory = [obj(i.key) for i in (a,b,current)]
        with self.assertRaises(policy.RetentionError):
            policy.classify(inventory,[cat("live",[current])],[],[a,b],[],NOW,True)
        result = policy.classify(inventory,[cat("live",[current])],[],[a,b],[],NOW,True,
                                 canonical_pack_keys=[b.key])
        self.assertIn(b.key,result.visible)
        self.assertIn(a.key,result.hide)
        self.assertEqual({item.key for item in result.archive},{a.key})
    def test_zero_byte_directory_marker_is_preserved_not_selectable(self):
        marker = obj("packs/old/", 0)
        current = pack((1,0,0),"packs/new/x.mw3pack")
        result = policy.classify([marker,obj(current.key)], [cat("asset",[current])],
                                 [], [], [], NOW, True)
        self.assertIn(marker.key,result.keep)
        self.assertNotIn(marker.key,{item.key for item in result.retire})
        with self.assertRaises(policy.RetentionError):
            policy.safe_key(marker.key)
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
        html = '<p id="pack-count">1 asset packs, 2 setup items, and 0 mod tools</p><table><tbody>'+rows+'<tr data-category="textures"><td><a href="https://playtest.corecritical.dev/'+p.key+'">Pack</a></td></tr></tbody></table><a href="https://playtest.corecritical.dev/setup/README.html">Guide</a>'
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

    def test_superseded_row_with_unrelated_link_blocks_publication(self):
        fixture = dict(self.fixture)
        html = fixture["index.html"].replace(
            b">Install</a></td></tr>",
            b'>Install</a><a href="https://playtest.corecritical.dev/setup/other.html">Other</a></td></tr>',
            1)
        fixture["index.html"] = html
        client = FakeListingClient(fixture)
        with self.assertRaises(policy.RetentionError):
            listings.prepare_listings(client, self.decision, self.artifacts)
        self.assertEqual(client.writes, 0)

    def test_unclassified_retained_checksum_basename_blocks_publication(self):
        fixture = dict(self.fixture)
        manifest = json.loads(fixture["packs.json"])
        other = {"key":"tools/other/setup-1.0.75.exe", "file":"setup-1.0.75.exe",
                 "bytes":10, "sha256":SHA}
        manifest["tools"] = [other]
        fixture["packs.json"] = json.dumps(manifest).encode()
        client = FakeListingClient(fixture)
        with self.assertRaises(policy.RetentionError):
            listings.prepare_listings(client, self.decision, self.artifacts)
        self.assertEqual(client.writes, 0)

    def test_missing_promoted_row_blocks_before_any_write(self):
        client = FakeListingClient(self.fixture)
        for prefix in policy.LISTING_PREFIXES:
            key = prefix + "/packs.json"
            manifest = json.loads(client.data[key])
            manifest["setup"] = [row for row in manifest["setup"] if row["key"] != self.new.key]
            client.data[key] = json.dumps(manifest).encode()
        with self.assertRaises(policy.RetentionError):
            listings.prepare_listings(client, self.decision, self.artifacts)
        self.assertEqual(client.writes, 0)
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


class FakeError(RuntimeError):
    def __init__(self, status):
        super().__init__(str(status))
        self.response = {"ResponseMetadata":{"HTTPStatusCode":status}}


class FakeStorage:
    def __init__(self):
        self.data = {}
        self.ignore_conditions = False
        self.deleted = []

    def put_object(self, Bucket, Key, Body, IfMatch=None, IfNoneMatch=None, **kwargs):
        if not self.ignore_conditions:
            if IfNoneMatch == "*" and Key in self.data:
                raise FakeError(412)
            if IfMatch and (Key not in self.data or self.head_object(Bucket, Key)["ETag"] != IfMatch):
                raise FakeError(412)
        self.data[Key] = Body

    def head_object(self, Bucket, Key):
        if Key not in self.data:
            raise FakeError(404)
        body = self.data[Key]
        return {"ETag":'"'+hashlib.md5(body).hexdigest()+'"',
                "ContentLength":len(body),"LastModified":NOW}

    def get_object(self, Bucket, Key, IfMatch=None):
        result = self.head_object(Bucket, Key)
        if IfMatch and result["ETag"] != IfMatch:
            raise FakeError(412)
        return {**result, "Body":io.BytesIO(self.data[Key])}

    def delete_object(self, Bucket, Key, IfMatch=None):
        if not self.ignore_conditions and IfMatch != self.head_object(Bucket, Key)["ETag"]:
            raise FakeError(412)
        self.data.pop(Key, None)
        self.deleted.append(Key)


class StorageTests(unittest.TestCase):
    def test_conditional_capability_probe_and_lock(self):
        client = FakeStorage()
        client.data["setup/README.html"] = b"unrelated"
        storage.probe_capability(client)
        self.assertEqual(client.data, {"setup/README.html":b"unrelated"})
        lock = storage.PublisherLock(client)
        with lock.held() as assert_lock:
            assert_lock()
            with self.assertRaises(FakeError):
                storage.PublisherLock(client).acquire()
            assert_lock()
        self.assertNotIn(storage.LOCK_KEY, client.data)
        client.ignore_conditions = True
        with self.assertRaises(policy.RetentionError):
            storage.probe_capability(client)

    def test_held_lock_refuses_other_owner(self):
        client = FakeStorage()
        lock = storage.PublisherLock(client)
        lock.acquire()
        client.data[storage.LOCK_KEY] = b"new owner"
        with self.assertRaises(policy.RetentionError):
            lock.release()
        self.assertEqual(client.data[storage.LOCK_KEY], b"new owner")

    def test_retirement_requires_verified_archive_and_fresh_reference(self):
        for family, key, role in ((("pack", "x"), "packs/old/x.mw3pack", "pack"),
                                  (("release", "corecritical", "windows", "x64"),
                                   "online-updates/old/1.0.74.zip", "payload")):
            with self.subTest(family=family):
                self.check_retirement_requires_archive(family, key, role)

    def check_retirement_requires_archive(self, family, key, role):
        client = FakeStorage()
        data = b"0123456789"
        client.data[key] = data
        original = storage.head(client, key)
        item = policy.Artifact(key, len(data), hashlib.sha256(data).hexdigest(),
                               family, (1,0,0), role, 1)
        decision = policy.Decision(frozenset(), frozenset({key}), frozenset(),
                                   (original,), (original,), 0, len(data), "fixture")
        class Archive:
            def verify(self, source, artifact):
                raise policy.RetentionError("HEL missing")

        with self.assertRaises(policy.RetentionError):
            storage.retire_objects(client, decision, {key:item}, Archive(),
                                   lambda:decision, lambda:None)
        self.assertIn(key,client.data)

        class Verified:
            def verify(self, source, artifact):
                return storage.ArchiveReceipt(source, artifact.sha256, "/archive/"+key)

        retained = dataclasses.replace(decision, retire=(), keep=frozenset({key}))
        snapshots = iter((decision, retained))
        self.assertEqual(storage.retire_objects(client, decision, {key:item}, Verified(),
                                               lambda:next(snapshots), lambda:None), ())
        self.assertIn(key,client.data)
        self.assertEqual(storage.retire_objects(client, decision, {key:item}, Verified(),
                                               lambda:decision, lambda:None),(key,))
        self.assertNotIn(key,client.data)

    def test_archive_path_and_receipt_validation(self):
        for host, root in (("-bad","/archive"),("hel","/archive/../bad")):
            with self.subTest(host=host,root=root), self.assertRaises(policy.RetentionError):
                storage.SshArchive(host, root)
        archive = storage.SshArchive("hel", "/archive")
        with self.assertRaises(policy.RetentionError):
            archive.paths("packs/../bad")
        item = pack((1,0,0),"packs/old/x.mw3pack")
        original = obj(item.key)
        archive.ensure_directory = lambda key: "/archive/"+key
        record = {"source":dataclasses.asdict(original),"sha256":item.sha256,
                  "destination":"/archive/"+item.key}
        commands = []
        def run(command):
            commands.append(command)
            return json.dumps(record).encode()
        archive.run = run
        archive.file_identity = lambda path: (original.size,item.sha256)
        self.assertEqual(archive.verify(original,item).sha256,item.sha256)
        self.assertTrue(any("sync -f --" in command for command in commands))
        archive.file_identity = lambda path: (original.size,"b"*64)
        with self.assertRaises(policy.RetentionError):
            archive.verify(original,item)


    def test_stream_hash_mismatch_never_renames_final_item(self):
        client = FakeStorage()
        item = pack((1,0,0),"packs/old/x.mw3pack")
        client.data[item.key] = b"0123456789"
        source = storage.head(client, item.key)
        archive = storage.SshArchive("hel","/archive")
        archive.ensure_directory = lambda key: "/archive/"+key
        commands = []
        def remote(command, input_data=None):
            commands.append(command)
            return b"no" if "printf no" in command else b""
        archive.run = remote
        process = mock.Mock()
        process.stdin = io.BytesIO()
        process.wait.return_value = 0
        process.poll.return_value = 0
        with mock.patch.object(storage.subprocess,"Popen",return_value=process):
            with self.assertRaises(policy.RetentionError):
                archive.ensure(client, source, item)
        self.assertFalse(any("mv -n" in command for command in commands))
        self.assertIn(item.key, client.data)

    def test_family_archive_routes_and_checks_exact_artifact(self):
        assets, releases = mock.Mock(), mock.Mock()
        archive = storage.FamilyArchive(assets, releases)
        a = pack((1,0,0), "packs/old/x.mw3pack")
        r = runtime((1,0,74), "online-updates/old/1.0.74.zip")
        for item, adapter in ((a, assets), (r, releases)):
            original = obj(item.key)
            archive.ensure(None, original, item)
            archive.verify(original, item)
            adapter.ensure.assert_called_once_with(None, original, item)
            adapter.verify.assert_called_once_with(original, item)


class AssetPromotionTests(unittest.TestCase):
    @staticmethod
    def document(sequence, issued, days):
        filename = "texture.mw3pack"
        return {"schema_version":1, "type":"corecritical-asset-pack-catalog-v1",
                "channel":"playtest", "sequence":sequence,
                "issued_utc":issued.isoformat(),
                "expires_utc":(issued + dt.timedelta(days=days)).isoformat(),
                "packs":[{"id":"texture", "version":"1.2.3", "archive":{
                    "url":f"https://{policy.ASSET_HOST}/packs/new/{filename}",
                    "filename":filename, "bytes":10, "sha256":SHA}}]}

    def check(self, new, old, same=False):
        candidate, live = b"new", b"old"
        if same:
            candidate = live
        with mock.patch.object(policy, "verified_payload", side_effect=[old, new]):
            promotion.validate_candidate(candidate, live, NOW)

    def test_new_candidate_lifetime_and_sequence(self):
        old = self.document(1, NOW-dt.timedelta(days=3), 30)
        self.check(old, old, same=True)
        self.check(self.document(2, NOW, 7), old)
        for candidate in (self.document(2, NOW, 8), self.document(1, NOW, 7),
                          self.document(2, NOW-dt.timedelta(days=2), 7),
                          self.document(2, NOW+dt.timedelta(hours=1), 7)):
            with self.subTest(candidate=candidate), self.assertRaises(policy.RetentionError):
                self.check(candidate, old)

    def test_refresh_expired_catalog_with_identical_archive_hash(self):
        old = self.document(1, NOW-dt.timedelta(days=8), 7)
        fresh = self.document(2, NOW, 7)
        with self.assertRaises(policy.RetentionError):
            self.check(old, old, same=True)
        self.check(fresh, old)
        self.assertEqual(fresh["packs"][0]["archive"], old["packs"][0]["archive"])

    def test_signature_failure_blocks_before_candidate_validation(self):
        with mock.patch.object(policy, "verified_payload", side_effect=policy.RetentionError("bad signature")):
            with self.assertRaises(policy.RetentionError):
                promotion.validate_candidate(b"new", b"old", NOW)


class DriverTests(unittest.TestCase):
    def test_dry_run_by_default_and_uncoordinated_apply_refused(self):
        configuration = {"schema_version":1,
                         "endpoint":"https://"+"a"*32+".r2.cloudflarestorage.com",
                         "routes":{}, "artifacts":[], "archive_host":"hel",
                         "asset_archive_root":"/assets", "release_archive_root":"/releases", "all_publishers_coordinated":False, "signed_history_complete":True}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"private.json"
            path.write_text(json.dumps(configuration))
            fake_boto = mock.Mock()
            reader = mock.Mock()
            result = policy.Decision(frozenset(),frozenset(),frozenset(),(),(),0,0,"fixture")
            reader.read.return_value = driver.Evidence(result,{}, {})
            with mock.patch.dict(sys.modules, {"boto3":fake_boto}), \
                    mock.patch.object(driver,"EvidenceReader", return_value=reader), \
                    mock.patch.object(storage,"probe_capability") as probe, \
                    mock.patch.object(driver,"reconcile") as reconcile:
                self.assertEqual(driver.main(["--config",str(path)]),0)
                reader.read.assert_called_once()
                probe.assert_not_called()
                reconcile.assert_not_called()
                self.assertEqual(driver.main(["--config",str(path),"--apply"]),2)
                probe.assert_not_called()
                self.assertEqual(driver.main(["--config",str(path),"--publish-command","echo"]),2)

    def test_unverified_live_route_does_not_produce_deletion_plan(self):
        client = mock.Mock()
        client.list_objects_v2.return_value = {"Contents":[],"IsTruncated":False}
        reader = driver.EvidenceReader(client,{"routes":{}, "signed_history_complete":True})
        with mock.patch.object(driver,"bounded_https",side_effect=policy.RetentionError("offline")):
            with self.assertRaises(policy.RetentionError):
                reader.read()
        client.delete_object.assert_not_called()

class PublicationWrapperTests(unittest.TestCase):
    def test_wrapper_runs_reconciliation_only_after_success(self):
        config = {"schema_version":1,
                  "endpoint":"https://"+"a"*32+".r2.cloudflarestorage.com",
                  "routes":{}, "artifacts":[], "archive_host":"hel",
                  "asset_archive_root":"/assets", "release_archive_root":"/releases", "all_publishers_coordinated":True, "signed_history_complete":True}
        events = []

        class FakeLock:
            def __init__(self, client):
                pass

            @contextlib.contextmanager
            def held(self):
                events.append("acquire")
                try:
                    yield lambda: events.append("verify")
                finally:
                    events.append("release")

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"config.json"
            path.write_text(json.dumps(config))
            def publish(command, check):
                events.append("publish")
                new_config = dict(config, rollback_keys=["online-updates/old/old.zip"])
                path.write_text(json.dumps(new_config))
            def reconcile(client, updated, lock):
                lock()
                self.assertEqual(updated["rollback_keys"],
                                 ["online-updates/old/old.zip"])
                events.append("reconcile")

            with mock.patch.dict(sys.modules,{"boto3":mock.Mock()}), \
                    mock.patch.object(storage,"probe_capability",side_effect=lambda client:events.append("probe")), \
                    mock.patch.object(storage,"PublisherLock",FakeLock), \
                    mock.patch.object(driver,"archive_live_catalogs",
                                      side_effect=lambda client, config, lock:events.append("archive-catalog")), \
                    mock.patch.object(driver.subprocess,"run",side_effect=publish), \
                    mock.patch.object(driver,"reconcile",side_effect=reconcile):
                self.assertEqual(driver.main(["--config",str(path),"--apply",
                                              "--publish-command","publisher"]),0)
            self.assertEqual(events,["probe","acquire","archive-catalog","publish",
                                     "archive-catalog","verify","reconcile","release"])

    def test_archive_live_catalog_is_immutable_and_verified(self):
        client = FakeStorage()
        document = AssetPromotionTests.document(37, dt.datetime.now(dt.timezone.utc), 7)
        for name, prefix in (("asset", "asset-pack-updates/catalogs/playtest"),
                             ("launcher", "online-updates/catalogs/playtest"),
                             ("native", "online-updates/catalogs/playtest/mw3-re")):
            with self.subTest(name=name):
                key = f"{prefix}/37.json"
                driver.archive_live_catalog(client, name, b"signed", document, lambda: None)
                self.assertEqual(client.data[key], b"signed")
                driver.archive_live_catalog(client, name, b"signed", document, lambda: None)
                client.data[key] = b"conflicting"
                with self.assertRaises(policy.RetentionError):
                    driver.archive_live_catalog(client, name, b"signed", document, lambda: None)
                self.assertEqual(client.data[key], b"conflicting")

    def test_missing_asset_history_coverage_blocks_evidence(self):
        client = mock.Mock()
        reader = driver.EvidenceReader(client, {"routes": {}})
        with self.assertRaisesRegex(policy.RetentionError, "signed catalog history"):
            reader.read()
        client.list_objects_v2.assert_not_called()

    def test_bundled_route_requires_current_promotion_receipt(self):
        release = runtime((1,0,76),"online-updates/current/1.0.76.zip")
        current = cat("launcher",[release])
        reader = driver.EvidenceReader(mock.Mock(),{})
        self.assertFalse(reader.bundle_receipt_valid([current]))
        reader.configuration["bundled_native_receipt"] = {
            "catalog_sequence":1,
            "launcher_payload_sha256":release.sha256,
            "verified_packaged_online_updates":{
                "schema_version":1, "catalog_url":driver.LIVE_URLS["launcher"],
                "channel":"playtest"},
            "packaged_config_verified":True}
        self.assertTrue(reader.bundle_receipt_valid([current]))
        reader.configuration["bundled_native_receipt"]["verified_packaged_online_updates"]["mw3_re_catalog_url"] = driver.LIVE_URLS["native"]
        self.assertFalse(reader.bundle_receipt_valid([current]))


if __name__ == "__main__":
    unittest.main()
