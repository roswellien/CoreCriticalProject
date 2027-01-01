"""Synthetic checks for the .mw3pack store container written by pack_store."""

import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest import mock
import zipfile

try:
    from compression import zstd
except ImportError:
    # Python older than 3.14 has no compression.zstd; the test classes skip then.
    zstd = None

import pack_store
from pack_store import (
    BANK_FORMAT,
    BLOB_PREFIX,
    BLOB_SUFFIX,
    INDEX_NAME,
    convert,
    is_store,
    main,
    read_file,
    read_store,
    split_bank,
    write_store,
)

# A few kilobytes of random data per entry, so parts do not compress to nothing.
ENTRY_SIZE = 4096
# Unique parts in the shared fixture: 4 entry payloads + 2 bank header/table
# parts + 1 small non-bank file. The empty file contributes no parts.
EXPECTED_BLOBS = 7


def make_bank(entries):
    """Build a synthetic color bank that bank_entries accepts.

    entries is a list of (name, payload). Layout: the 24-byte header
    struct.pack("<6I", 0, 1, 0, count, 0, 0), then one 40-byte record per entry
    exactly as bank_entries parses it, struct.pack("<32sII", name, offset,
    0xFFFFFFFF), then the entry payloads back to back.
    """
    count = len(entries)
    header = struct.pack("<6I", 0, 1, 0, count, 0, 0)
    records = bytearray()
    payloads = bytearray()
    position = 24 + 40 * count
    for name, payload in entries:
        records.extend(struct.pack("<32sII", name.encode("ascii"), position, 0xFFFFFFFF))
        position += len(payload)
    for _name, payload in entries:
        payloads.extend(payload)
    return header + bytes(records) + bytes(payloads)


def make_sources(root):
    """Write the shared fixture and return (files, sources, manifest_bytes).

    Two banks share two of their three entries; there is also one small
    non-bank file and one empty file. files maps packed path to content bytes,
    sources maps packed path to the source file, and manifest_bytes is the
    pack.json describing the same content.
    """
    entry_alpha = os.urandom(ENTRY_SIZE)
    entry_bravo = os.urandom(ENTRY_SIZE)
    entry_charlie = os.urandom(ENTRY_SIZE)
    entry_foxtrot = os.urandom(ENTRY_SIZE)
    files = {
        "textures/bank-one.zbd": make_bank(
            [("Alpha", entry_alpha), ("Bravo", entry_bravo), ("Charlie", entry_charlie)]
        ),
        "textures/bank-two.zbd": make_bank(
            [("Delta", entry_alpha), ("Echo", entry_bravo), ("Foxtrot", entry_foxtrot)]
        ),
        "readme.txt": os.urandom(200),
        "empty.dat": b"",
    }
    formats = {
        "textures/bank-one.zbd": BANK_FORMAT,
        "textures/bank-two.zbd": BANK_FORMAT,
        "readme.txt": "text",
        "empty.dat": "raw",
    }
    sources = {}
    for packed_path, data in files.items():
        source = root / "sources" / packed_path
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_bytes(data)
        sources[packed_path] = source
    manifest = {
        # A store container needs manifest schema 2; the launcher refuses any
        # other schema for it.
        "schema_version": 2,
        "files": {
            packed_path: {
                "bytes": len(data),
                "sha256": hashlib.sha256(data).hexdigest(),
                "format": formats[packed_path],
            }
            for packed_path, data in files.items()
        },
    }
    manifest_bytes = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
    return files, sources, manifest_bytes


@unittest.skipUnless(zstd, "needs Python 3.14 compression.zstd")
class ModelReleaseTests(unittest.TestCase):
    def test_approved_pack_and_unapproved_readback(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "candidate.mw3pack"
            _, sources, manifest_bytes = make_sources(Path(temp))
            manifest = json.loads(manifest_bytes)
            manifest["id"] = "com.mw3remaster.mw5-mechs"
            manifest["native_payload"] = {"required_capabilities": {"mech-headlights": 2}}
            pinned = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
            expected_digest = hashlib.sha256(pinned).hexdigest()
            manifest.update(version="1.5.5", description="Test model pack")
            data = json.dumps(manifest).encode()

            with mock.patch.object(pack_store, "MODEL_RELEASE_SHA256", expected_digest):
                write_store(path, data, sources)
                self.assertEqual(read_store(path)[0], manifest)
                pack_store._check_model_release(dict(manifest, version="1.10.0"))
                for change in ({"native_payload": {}}, {"files": {}}, {"files": {"mesh": {}}}):
                    with self.subTest(change=change), self.assertRaises(ValueError):
                        pack_store._check_model_release(dict(manifest, **change))

            with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_SHA256"):
                read_store(path)
            with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_SHA256"):
                write_store(path, data, sources)

    def test_malformed_version_and_release_boundary(self):
        check = pack_store._check_model_release
        check({"id": "unrelated"})
        check({"id": None})
        model = {"id": "com.mw3remaster.mw5-mechs"}
        check(dict(model, version="1.5.4"))
        for version in (None, "1.0", "1.05.3", "1.-1.0", "1. 1.0", "1.5.5", "1.10.0", "2.0.0"):
            with self.subTest(version=version), self.assertRaises(ValueError):
                check(dict(model, version=version))

    def test_1_5_7_cross_version_guard(self):
        def canonical_digest(manifest_dict):
            canonical = {
                k: v for k, v in manifest_dict.items() if k not in ("version", "description")
            }
            payload = json.dumps(canonical, sort_keys=True, separators=(",", ":")).encode()
            return hashlib.sha256(payload).hexdigest()

        def rewrite_manifest(source_path, dest_path, manifest_dict):
            with zipfile.ZipFile(source_path) as src, zipfile.ZipFile(dest_path, "w") as dst:
                for info in src.infolist():
                    raw = (
                        json.dumps(manifest_dict).encode()
                        if info.filename == "pack.json"
                        else src.read(info.filename)
                    )
                    dst.writestr(info.filename, raw, compress_type=info.compress_type)

        self.assertEqual(
            pack_store.MODEL_RELEASE_1_5_7_SHA256,
            "bef9464ad2288549e2a27dd81ed56bfd056d3dbe67cf6a39667fefc5e8325203",
        )
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            _, sources, manifest_bytes = make_sources(root)
            old_base = json.loads(manifest_bytes)
            old_base["id"] = "com.mw3remaster.mw5-mechs"
            old_base["native_payload"] = {"required_capabilities": {"mech-headlights": 2}}
            new_base = json.loads(json.dumps(old_base))
            new_base["native_payload"]["release_tag"] = "1.5.7-verified"

            old_digest = canonical_digest(old_base)
            new_digest = canonical_digest(new_base)
            self.assertNotEqual(old_digest, new_digest)

            old_manifest = dict(old_base, version="1.5.5", description="Historical pin")
            new_manifest = dict(new_base, version="1.5.7", description="Verified 1.5.7 pin")
            old_path = root / "old.mw3pack"
            new_path = root / "new.mw3pack"

            with (
                mock.patch.object(pack_store, "MODEL_RELEASE_SHA256", old_digest),
                mock.patch.object(pack_store, "MODEL_RELEASE_1_5_7_SHA256", new_digest),
            ):
                # Both pins succeed on write and read for their respective versions.
                write_store(old_path, json.dumps(old_manifest).encode(), sources)
                self.assertEqual(read_store(old_path)[0], old_manifest)
                write_store(new_path, json.dumps(new_manifest).encode(), sources)
                self.assertEqual(read_store(new_path)[0], new_manifest)
                pack_store._check_model_release(dict(new_manifest, description="Other text"))

                # Historical <=1.5.4 bypass remains intact for non-1.5.7 digests.
                legacy_manifest = dict(old_base, version="1.5.4", description="Legacy")
                legacy_path = root / "legacy.mw3pack"
                write_store(legacy_path, json.dumps(legacy_manifest).encode(), sources)
                self.assertEqual(read_store(legacy_path)[0], legacy_manifest)
                pack_store._check_model_release(
                    {"id": "com.mw3remaster.mw5-mechs", "version": "1.5.4", "files": {"a": {}}}
                )

                # 1.5.7 rejects the old digest on both write and read.
                old_as_157 = dict(old_base, version="1.5.7", description="Cross-version")
                with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                    write_store(root / "bad-157.mw3pack", json.dumps(old_as_157).encode(), sources)
                tampered_157 = root / "tampered-157.mw3pack"
                rewrite_manifest(old_path, tampered_157, old_as_157)
                with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                    read_store(tampered_157)

                # New digest is rejected under every other version, including <=1.5.4.
                for wrong_version in (
                    "0.9.0",
                    "1.5.4",
                    "1.5.5",
                    "1.5.6",
                    "1.5.8",
                    "1.10.0",
                    "2.0.0",
                ):
                    candidate = dict(new_base, version=wrong_version, description="Wrong version")
                    with self.subTest(wrong_version=wrong_version):
                        with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                            pack_store._check_model_release(candidate)
                for wrong_version in ("1.5.4", "1.5.5"):
                    candidate = dict(new_base, version=wrong_version, description="Wrong version")
                    with self.subTest(store_wrong_version=wrong_version):
                        with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                            write_store(
                                root / f"wrong-{wrong_version}.mw3pack",
                                json.dumps(candidate).encode(),
                                sources,
                            )
                        tampered = root / f"tampered-{wrong_version}.mw3pack"
                        rewrite_manifest(new_path, tampered, candidate)
                        with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                            read_store(tampered)

                # Corruption of 1.5.7 payload is rejected on write, read and direct check.
                for change in ({"native_payload": {}}, {"files": {}}, {"files": {"mesh": {}}}):
                    corrupt = dict(new_manifest, **change)
                    with self.subTest(change=change):
                        with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                            pack_store._check_model_release(corrupt)
                corrupt_157 = dict(new_manifest, native_payload={})
                with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                    write_store(
                        root / "corrupt-157.mw3pack", json.dumps(corrupt_157).encode(), sources
                    )
                tampered_corrupt = root / "tampered-corrupt-157.mw3pack"
                rewrite_manifest(new_path, tampered_corrupt, corrupt_157)
                with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                    read_store(tampered_corrupt)

                # Malformed versions with the new digest are rejected.
                for bad_version in (None, "1.5", "01.5.7", "1.5.07", "1.5.7.0"):
                    with self.subTest(bad_version=bad_version), self.assertRaises(ValueError):
                        pack_store._check_model_release(dict(new_base, version=bad_version))

            # Unmocked real constants reject the synthetic 1.5.7 archive on both read and write.
            with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                read_store(new_path)
            with self.assertRaisesRegex(ValueError, "MODEL_RELEASE_1_5_7_SHA256"):
                write_store(root / "unmocked-157.mw3pack", json.dumps(new_manifest).encode(), sources)


@unittest.skipUnless(zstd, "needs Python 3.14 compression.zstd")
class PackStoreTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def make_store(self):
        """Write the fixture as a store container in the temporary folder."""
        files, sources, manifest_bytes = make_sources(self.root)
        archive_path = self.root / "pack.mw3pack"
        blob_count = write_store(archive_path, manifest_bytes, sources)
        return files, sources, manifest_bytes, archive_path, blob_count

    def rewrite_archive(self, source_path, tag, changes=None, extra=None, compress_types=None):
        """Copy a zip member by member with replacements, drops and additions.

        changes maps a member name to replacement bytes (None drops the member);
        extra maps new member names to bytes; compress_types maps a member name
        to the zip compression to write it with (default ZIP_STORED).
        """
        changes = changes or {}
        extra = extra or {}
        compress_types = compress_types or {}
        destination = self.root / ("broken-" + tag + ".mw3pack")
        with zipfile.ZipFile(source_path) as archive:
            members = [(info.filename, archive.read(info.filename)) for info in archive.infolist()]
        with zipfile.ZipFile(destination, "w") as archive:
            for name, data in members:
                if name in changes:
                    data = changes[name]
                    if data is None:
                        continue
                compress_type = compress_types.get(name, zipfile.ZIP_STORED)
                archive.writestr(name, data, compress_type=compress_type)
            for name, data in extra.items():
                compress_type = compress_types.get(name, zipfile.ZIP_STORED)
                archive.writestr(name, data, compress_type=compress_type)
        return destination

    def rewrite_first_part(self, archive_path, tag, **part_changes):
        """Copy the store with the first index part of the first file changed."""
        with zipfile.ZipFile(archive_path) as archive:
            index = json.loads(archive.read(INDEX_NAME))
        first_with_parts = next(
            packed_path for packed_path in sorted(index["files"]) if index["files"][packed_path]
        )
        index["files"][first_with_parts][0].update(part_changes)
        index_bytes = json.dumps(index, sort_keys=True, separators=(",", ":")).encode()
        return self.rewrite_archive(archive_path, tag, changes={INDEX_NAME: index_bytes})

    def test_write_store_stores_each_unique_part_once(self):
        _files, _sources, _manifest, archive_path, blob_count = self.make_store()
        self.assertEqual(blob_count, EXPECTED_BLOBS)
        with zipfile.ZipFile(archive_path) as archive:
            names = archive.namelist()
            blob_names = [name for name in names if name.startswith(BLOB_PREFIX)]
            self.assertEqual(len(blob_names), EXPECTED_BLOBS)
            self.assertEqual(set(names), {"pack.json", INDEX_NAME} | set(blob_names))
            for name in blob_names:
                self.assertTrue(name.endswith(BLOB_SUFFIX))
                digest = Path(name).name[: -len(BLOB_SUFFIX)]
                self.assertEqual(len(digest), 64)
                self.assertEqual(digest, digest.lower())
                self.assertEqual(archive.getinfo(name).compress_type, zipfile.ZIP_STORED)

    def test_read_store_round_trips_every_file(self):
        files, _sources, manifest_bytes, archive_path, blob_count = self.make_store()
        manifest, read_blobs = read_store(archive_path)
        self.assertEqual(read_blobs, blob_count)
        self.assertEqual(set(manifest["files"]), set(files))
        with zipfile.ZipFile(archive_path) as archive:
            self.assertEqual(archive.read("pack.json"), manifest_bytes)
            index = json.loads(archive.read(INDEX_NAME))
            rebuilt = {}
            for packed_path, parts in index["files"].items():
                content = bytearray()
                for part in parts:
                    member = BLOB_PREFIX + part["blob"] + BLOB_SUFFIX
                    content.extend(zstd.decompress(archive.read(member)))
                rebuilt[packed_path] = bytes(content)
        self.assertEqual(rebuilt, files)
        self.assertEqual(index["schema_version"], 1)
        self.assertEqual(index["files"]["empty.dat"], [])

    def test_read_store_rejects_corrupt_archives(self):
        _files, _sources, _manifest, archive_path, _count = self.make_store()
        with zipfile.ZipFile(archive_path) as archive:
            blob_name = next(name for name in archive.namelist() if name.startswith(BLOB_PREFIX))
            blob_data = archive.read(blob_name)
            index = json.loads(archive.read(INDEX_NAME))
        flipped = bytearray(blob_data)
        flipped[len(flipped) // 2] ^= 0xFF
        wrong_index = json.loads(json.dumps(index))
        filled = [
            packed_path
            for packed_path in sorted(wrong_index["files"])
            if wrong_index["files"][packed_path]
        ]
        first_with_parts = filled[0]
        wrong_index["files"][first_with_parts][0]["bytes"] += 1
        wrong_index_bytes = json.dumps(wrong_index, sort_keys=True, separators=(",", ":")).encode()
        cases = [
            ("flipped-blob-byte", {blob_name: bytes(flipped)}, {}, None),
            ("missing-blob", {blob_name: None}, {}, "closure"),
            ("extra-member", {}, {"extra.txt": b"surprise"}, "closure"),
            ("wrong-part-bytes", {INDEX_NAME: wrong_index_bytes}, {}, "size mismatch"),
        ]
        for tag, changes, extra, message in cases:
            with self.subTest(tag=tag):
                broken = self.rewrite_archive(archive_path, tag, changes, extra)
                if message is None:
                    with self.assertRaises(ValueError):
                        read_store(broken)
                else:
                    with self.assertRaisesRegex(ValueError, message):
                        read_store(broken)

    def test_write_store_rejects_reserved_and_mismatched_inputs(self):
        _files, sources, manifest_bytes, _archive, _count = self.make_store()
        reserved_source = self.root / "sources" / "reserved.bin"
        reserved_source.write_bytes(b"x")
        for reserved in (INDEX_NAME, "MW3PACK-STORE.JSON", "blobs/x", "BLOBS/x"):
            bad = json.loads(manifest_bytes)
            bad["files"][reserved] = {"bytes": 1, "sha256": "0" * 64, "format": "raw"}
            # A matching source keeps the sources check from also passing, so
            # only the reserved-name error can fire.
            bad_sources = dict(sources)
            bad_sources[reserved] = reserved_source
            bad_bytes = json.dumps(bad, sort_keys=True, separators=(",", ":")).encode()
            with self.subTest(reserved=reserved):
                with self.assertRaisesRegex(ValueError, "reserved"):
                    write_store(self.root / "bad.mw3pack", bad_bytes, bad_sources)
        trimmed = dict(sources)
        trimmed.pop(sorted(trimmed)[0])
        with self.assertRaises(ValueError):
            write_store(self.root / "bad.mw3pack", manifest_bytes, trimmed)
        changed = json.loads(manifest_bytes)
        changed["files"]["readme.txt"]["sha256"] = "0" * 64
        changed_bytes = json.dumps(changed, sort_keys=True, separators=(",", ":")).encode()
        with self.assertRaisesRegex(ValueError, "Source changed"):
            write_store(self.root / "bad.mw3pack", changed_bytes, sources)

    def test_read_store_rejects_a_zip_compressed_blob(self):
        _files, _sources, _manifest, archive_path, _count = self.make_store()
        with zipfile.ZipFile(archive_path) as archive:
            blob_name = next(
                name for name in archive.namelist() if name.startswith(BLOB_PREFIX)
            )
        broken = self.rewrite_archive(
            archive_path, "deflated-blob", compress_types={blob_name: zipfile.ZIP_DEFLATED}
        )
        with self.assertRaisesRegex(ValueError, "must not be zip-compressed"):
            read_store(broken)

    def test_read_store_rejects_a_zero_byte_part(self):
        _files, _sources, _manifest, archive_path, _count = self.make_store()
        broken = self.rewrite_first_part(archive_path, "zero-part-bytes", bytes=0)
        with self.assertRaisesRegex(ValueError, "Invalid store part"):
            read_store(broken)

    def test_read_store_rejects_an_uppercase_blob_hash(self):
        _files, _sources, _manifest, archive_path, _count = self.make_store()
        broken = self.rewrite_first_part(archive_path, "uppercase-blob-hash", blob="A" * 64)
        with self.assertRaisesRegex(ValueError, "Invalid store part"):
            read_store(broken)

    def test_write_store_skips_zero_length_parts(self):
        _files, sources, manifest_bytes = make_sources(self.root)
        # bank_entries never yields a zero-length entry today, so pad the split
        # with one to prove write_store drops it instead of writing a 0-byte
        # part (the launcher refuses those).
        real_split_bank = pack_store.split_bank

        def padded_split_bank(path):
            parts = list(real_split_bank(path))
            offset, length = parts[-1]
            return parts + [(offset + length, 0)]

        with mock.patch.object(pack_store, "split_bank", padded_split_bank):
            archive_path = self.root / "pack.mw3pack"
            blob_count = write_store(archive_path, manifest_bytes, sources)
        self.assertEqual(blob_count, EXPECTED_BLOBS)
        with zipfile.ZipFile(archive_path) as archive:
            index = json.loads(archive.read(INDEX_NAME))
            for parts in index["files"].values():
                for part in parts:
                    self.assertGreaterEqual(part["bytes"], 1)
        _manifest, read_blobs = read_store(archive_path)
        self.assertEqual(read_blobs, EXPECTED_BLOBS)

    def test_read_file_returns_each_packed_file(self):
        files, _sources, _manifest, archive_path, _count = self.make_store()
        with zipfile.ZipFile(archive_path) as archive:
            for packed_path, data in files.items():
                self.assertEqual(read_file(archive, packed_path), data)

    def test_split_bank_covers_the_bank_exactly(self):
        files, sources, _manifest = make_sources(self.root)
        parts = split_bank(sources["textures/bank-one.zbd"])
        # One header/table part plus one part per entry.
        self.assertEqual(len(parts), 4)
        covered = 0
        for offset, length in parts:
            self.assertEqual(offset, covered)
            covered += length
        self.assertEqual(covered, len(files["textures/bank-one.zbd"]))

    def test_convert_produces_a_verifiable_store(self):
        files, _sources, manifest_bytes = make_sources(self.root)
        zip_pack = self.root / "input.mw3pack"
        with zipfile.ZipFile(zip_pack, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("pack.json", manifest_bytes)
            for packed_path, data in files.items():
                archive.writestr(packed_path, data)
        self.assertFalse(is_store(zip_pack))
        output = self.root / "output.mw3pack"
        blob_count = convert(zip_pack, output)
        self.assertEqual(blob_count, EXPECTED_BLOBS)
        self.assertTrue(is_store(output))
        _manifest, read_blobs = read_store(output)
        self.assertEqual(read_blobs, EXPECTED_BLOBS)
        with zipfile.ZipFile(output) as archive:
            self.assertEqual(archive.read("pack.json"), manifest_bytes)
        with contextlib.redirect_stdout(io.StringIO()) as captured:
            result = main(["verify", str(output)])
        self.assertEqual(result, 0)
        lines = captured.getvalue().strip().splitlines()
        self.assertEqual(len(lines), 1)
        self.assertIn("output.mw3pack", lines[0])
        self.assertIn(f"{EXPECTED_BLOBS} blobs", lines[0])
        # The temporary extraction folder next to the output is always removed.
        remaining = sorted(path.name for path in self.root.iterdir())
        self.assertEqual(remaining, ["input.mw3pack", "output.mw3pack", "sources"])

    def test_main_convert_reports_one_line(self):
        files, _sources, manifest_bytes = make_sources(self.root)
        zip_pack = self.root / "input.mw3pack"
        with zipfile.ZipFile(zip_pack, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("pack.json", manifest_bytes)
            for packed_path, data in files.items():
                archive.writestr(packed_path, data)
        output = self.root / "converted.mw3pack"
        with contextlib.redirect_stdout(io.StringIO()) as captured:
            result = main(["convert", str(zip_pack), str(output)])
        self.assertEqual(result, 0)
        self.assertTrue(is_store(output))
        lines = captured.getvalue().strip().splitlines()
        self.assertEqual(len(lines), 1)
        self.assertIn("converted.mw3pack", lines[0])
        self.assertIn(f"{EXPECTED_BLOBS} blobs", lines[0])

    def test_convert_rejects_an_already_stored_pack(self):
        _files, _sources, _manifest, archive_path, _count = self.make_store()
        with self.assertRaises(ValueError):
            convert(archive_path, self.root / "again.mw3pack")

    def test_store_refuses_a_manifest_that_is_not_schema_2(self):
        _files, sources, manifest_bytes = make_sources(self.root)
        # A bool is an int in Python, but True is not the integer 2.
        for schema in (1, True):
            with self.subTest(schema=schema):
                manifest = json.loads(manifest_bytes)
                manifest["schema_version"] = schema
                bad_bytes = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
                archive_path = self.root / "bad-schema.mw3pack"
                with self.assertRaisesRegex(
                    ValueError, "Store containers require manifest schema 2"
                ):
                    write_store(archive_path, bad_bytes, sources)
                # write_store refuses the manifest before anything is written.
                self.assertFalse(archive_path.exists())
        # read_store refuses the same manifest in an otherwise valid store
        # container, rebuilt the way the other rejection tests build archives.
        _files, _sources, _manifest, archive_path, _count = self.make_store()
        legacy = json.loads(manifest_bytes)
        legacy["schema_version"] = 1
        legacy_bytes = json.dumps(legacy, sort_keys=True, separators=(",", ":")).encode()
        broken = self.rewrite_archive(
            archive_path, "legacy-manifest", changes={"pack.json": legacy_bytes}
        )
        with self.assertRaisesRegex(ValueError, "Store containers require manifest schema 2"):
            read_store(broken)

    def test_convert_refuses_a_schema_1_zip_pack_before_extracting(self):
        files, _sources, manifest_bytes = make_sources(self.root)
        legacy = json.loads(manifest_bytes)
        legacy["schema_version"] = 1
        legacy_bytes = json.dumps(legacy, sort_keys=True, separators=(",", ":")).encode()
        zip_pack = self.root / "input.mw3pack"
        with zipfile.ZipFile(zip_pack, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("pack.json", legacy_bytes)
            for packed_path, data in files.items():
                archive.writestr(packed_path, data)
        output = self.root / "output.mw3pack"
        with self.assertRaisesRegex(ValueError, "Store containers require manifest schema 2"):
            convert(zip_pack, output)
        self.assertFalse(output.exists())
        # No temporary extraction folder was left next to the output either.
        remaining = sorted(path.name for path in self.root.iterdir())
        self.assertEqual(remaining, ["input.mw3pack", "sources"])

    def test_convert_rejects_unsafe_manifest_paths(self):
        files, _sources, base_manifest_bytes = make_sources(self.root)
        unsafe_paths = [
            "../escape.bin",
            "C:x",
            "a\\b",
            "a/./b",
            "NUL",
            "a/con.txt",
            "a/b.",
        ]
        for unsafe in unsafe_paths:
            with self.subTest(unsafe=unsafe):
                manifest = json.loads(base_manifest_bytes)
                manifest["files"][unsafe] = {
                    "bytes": 1,
                    "sha256": hashlib.sha256(b"x").hexdigest(),
                    "format": "raw",
                }
                manifest_bytes = json.dumps(
                    manifest, sort_keys=True, separators=(",", ":")
                ).encode()
                zip_pack = self.root / "input.mw3pack"
                with zipfile.ZipFile(zip_pack, "w", zipfile.ZIP_DEFLATED) as archive:
                    archive.writestr("pack.json", manifest_bytes)
                    for packed_path, data in files.items():
                        archive.writestr(packed_path, data)
                    archive.writestr(unsafe, b"x")
                output = self.root / "output.mw3pack"
                with self.assertRaisesRegex(ValueError, "Unsafe path"):
                    convert(zip_pack, output)
                self.assertFalse(output.exists())
                self.assertFalse((self.root / "output.mw3pack.partial").exists())
                remaining = sorted(path.name for path in self.root.iterdir())
                self.assertEqual(remaining, ["input.mw3pack", "sources"])

    def test_convert_removes_the_partial_file_when_packaging_fails(self):
        files, _sources, manifest_bytes = make_sources(self.root)
        zip_pack = self.root / "input.mw3pack"
        with zipfile.ZipFile(zip_pack, "w", zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("pack.json", manifest_bytes)
            for packed_path, data in files.items():
                archive.writestr(packed_path, data)
        output = self.root / "output.mw3pack"
        partial_path = self.root / "output.mw3pack.partial"

        def failing_write_store(archive_path, _manifest_bytes, _sources):
            Path(archive_path).write_bytes(b"a few bytes of partial output")
            raise ValueError("simulated packaging failure")

        with mock.patch("pack_store.write_store", new=failing_write_store):
            with self.assertRaisesRegex(ValueError, "simulated packaging failure"):
                convert(zip_pack, output)
        self.assertFalse(output.exists())
        self.assertFalse(partial_path.exists())
        remaining = sorted(path.name for path in self.root.iterdir())
        self.assertEqual(remaining, ["input.mw3pack", "sources"])


@unittest.skipUnless(zstd, "needs Python 3.14 compression.zstd")
class BuilderArchiveTests(unittest.TestCase):
    """The environment pack builder writes and verifies both container layouts."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def test_write_archive_supports_zip_and_store(self):
        # Imported here: the builder pulls in heavy sibling modules (numpy, PIL).
        import build_environment_packs
        import pack_store

        _files, sources, manifest_bytes = make_sources(self.root)
        # verify_archive also reads the registry member, so this fixture adds
        # one at the builder's REGISTRY path with a matching manifest entry.
        registry_bytes = json.dumps({"schema_version": 2, "fixture": "builder"}).encode()
        manifest = json.loads(manifest_bytes)
        manifest["files"][build_environment_packs.REGISTRY] = {
            "bytes": len(registry_bytes),
            "sha256": hashlib.sha256(registry_bytes).hexdigest(),
            "format": "json",
        }
        manifest_bytes = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode()
        registry_source = self.root / "sources" / build_environment_packs.REGISTRY
        registry_source.parent.mkdir(parents=True, exist_ok=True)
        registry_source.write_bytes(registry_bytes)
        sources[build_environment_packs.REGISTRY] = registry_source
        stage = self.root / "stage"
        stage.mkdir()
        (stage / "pack.json").write_bytes(manifest_bytes)

        zip_path = self.root / "zip.mw3pack"
        store_path = self.root / "store.mw3pack"
        build_environment_packs.write_archive(zip_path, stage, sources, manifest, "zip")
        build_environment_packs.write_archive(store_path, stage, sources, manifest, "store")

        # Both containers pass the builder's own archive verification.
        self.assertEqual(build_environment_packs.verify_archive(zip_path), manifest)
        self.assertEqual(build_environment_packs.verify_archive(store_path), manifest)
        with zipfile.ZipFile(zip_path) as archive:
            zip_manifest_bytes = archive.read("pack.json")
        with zipfile.ZipFile(store_path) as archive:
            store_manifest_bytes = archive.read("pack.json")
        self.assertEqual(zip_manifest_bytes, manifest_bytes)
        self.assertEqual(store_manifest_bytes, manifest_bytes)
        self.assertFalse(pack_store.is_store(zip_path))
        self.assertTrue(pack_store.is_store(store_path))
        with self.assertRaises(ValueError):
            build_environment_packs.write_archive(
                self.root / "bad.mw3pack", stage, sources, manifest, "tar"
            )


if __name__ == "__main__":
    unittest.main()
