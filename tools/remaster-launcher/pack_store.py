"""Store-container layout for .mw3pack archives.

A .mw3pack is a zip file with pack.json at its root; pack.json maps each packed
path to {"bytes": n, "sha256": "<hex>", "format": "<name>"} (other keys may
exist). The classic layout stores every packed file as one deflated zip member
with the same name. This module writes and verifies a second layout of the same
zip, the "store container", which stores each unique piece of data once:

- pack.json: the given bytes, unchanged, as a zip member.
- mw3pack-store.json: {"schema_version": 1, "files": {"<path>": [{"blob":
  "<64 lowercase hex>", "bytes": <n>}, ...]}}. It lists every path in pack.json
  files with its ordered parts; a file's content is its parts concatenated, and
  an empty file has an empty list.
- blobs/<sha256 of the uncompressed part>.zst: one zip-STORED member per unique
  hash, however many files or parts reference it, holding exactly one zstd
  frame that records the content size in its header.

Nothing else is in the archive. Texture banks (format ZBD-texture-v1) are split
into a header/table part plus one part per entry, so banks that share entries
share blobs.
"""

import argparse
from collections import deque
from concurrent.futures import Future, ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import zipfile

from compression import zstd

INDEX_NAME = "mw3pack-store.json"
BLOB_PREFIX = "blobs/"
BLOB_SUFFIX = ".zst"
BANK_FORMAT = "ZBD-texture-v1"
COMPRESSION_LEVEL = 19


def split_bank(path: Path) -> list[tuple[int, int]]:
    """Split a texture bank into ordered (offset, length) parts.

    The first part runs from 0 to the first entry's offset (header and table),
    then there is one part per entry in offset order. bank_entries already
    rejects out-of-order or out-of-file entries, so the exact-coverage check
    below only fails if the file changed while it was being read.
    """
    # Imported here so that importing pack_store stays cheap.
    from prepare_surface_normals import bank_entries

    path = Path(path)
    entries = bank_entries(path)
    size = path.stat().st_size
    ordered = sorted(entries.values())
    parts = [(0, ordered[0][0])]
    for offset, length in ordered:
        parts.append((offset, length))
    covered = 0
    for offset, length in parts:
        if offset != covered:
            raise ValueError("Texture bank parts do not cover the file exactly")
        covered = offset + length
    if covered != size:
        raise ValueError("Texture bank parts do not cover the file exactly")
    return parts


def write_store(archive_path: Path, manifest_bytes: bytes, sources: dict[str, Path]) -> int:
    """Write a store container and return the number of blob members written.

    manifest_bytes is the exact bytes of pack.json; sources maps every path in
    its files table to the source file to pack. Each unique part is compressed
    once into a blobs/<sha256>.zst member, so files sharing content share blobs.
    """
    manifest = json.loads(manifest_bytes)
    files = manifest.get("files")
    if not isinstance(files, dict):
        raise ValueError("Manifest has no files table")
    for packed_path in files:
        lowered = packed_path.lower()
        if lowered == INDEX_NAME or lowered.startswith(BLOB_PREFIX):
            raise ValueError("Manifest path is reserved by the store container: " + packed_path)
    if set(sources) != set(files):
        raise ValueError("Sources do not match the manifest files")

    archive_path = Path(archive_path)
    index_files: dict[str, list[dict]] = {}
    seen_hashes: set[str] = set()
    pending: deque[tuple[str, Future[bytes]]] = deque()
    blob_count = 0
    # zstd compression releases the GIL, so a few worker threads compress while
    # the calling thread reads sources and writes the zip. Capping the in-flight
    # parts at workers * 2 keeps only a few part buffers alive at once instead of
    # one per file.
    workers = min(8, (os.cpu_count() or 1) + 4)

    def compress_part(data: bytes) -> bytes:
        return zstd.compress(data, level=COMPRESSION_LEVEL)

    def write_oldest_blob(archive: zipfile.ZipFile) -> None:
        # Only the calling thread touches the zip; workers just compress parts.
        nonlocal blob_count
        part_hash, future = pending.popleft()
        compressed = future.result()
        member_name = BLOB_PREFIX + part_hash + BLOB_SUFFIX
        archive.writestr(member_name, compressed, compress_type=zipfile.ZIP_STORED)
        blob_count += 1

    with zipfile.ZipFile(
        archive_path, "w", compression=zipfile.ZIP_DEFLATED, allowZip64=True
    ) as archive:
        archive.writestr("pack.json", manifest_bytes)
        executor = ThreadPoolExecutor(max_workers=workers)
        try:
            for packed_path in sorted(files):
                entry = files[packed_path]
                source = Path(sources[packed_path])
                if entry.get("format") == BANK_FORMAT:
                    parts = split_bank(source)
                else:
                    size = source.stat().st_size
                    parts = [] if size == 0 else [(0, size)]
                file_hash = hashlib.sha256()
                file_size = 0
                index_parts = []
                with source.open("rb") as stream:
                    for offset, length in parts:
                        stream.seek(offset)
                        data = stream.read(length)
                        if len(data) != length:
                            raise ValueError("Source changed during packaging")
                        part_hash = hashlib.sha256(data).hexdigest()
                        file_hash.update(data)
                        file_size += length
                        index_parts.append({"blob": part_hash, "bytes": length})
                        if part_hash not in seen_hashes:
                            seen_hashes.add(part_hash)
                            pending.append((part_hash, executor.submit(compress_part, data)))
                        while len(pending) >= workers * 2:
                            write_oldest_blob(archive)
                if file_size != entry["bytes"] or file_hash.hexdigest() != entry["sha256"]:
                    raise ValueError("Source changed during packaging")
                index_files[packed_path] = index_parts
            while pending:
                write_oldest_blob(archive)
        finally:
            executor.shutdown(wait=True)

        index = {"schema_version": 1, "files": index_files}
        index_bytes = json.dumps(index, sort_keys=True, separators=(",", ":")).encode()
        archive.writestr(INDEX_NAME, index_bytes)
    return blob_count


def read_store(archive_path: Path) -> tuple[dict, int]:
    """Verify a store container and return (pack.json dict, blob member count).

    The archive must contain exactly pack.json, the index and the blobs the
    index references. Every part is decompressed one blob at a time (a whole
    file is never held in memory), checked against the index, and fed into its
    file's running hash, which is finally checked against pack.json.
    """
    with zipfile.ZipFile(archive_path) as archive:
        names = archive.namelist()
        if len(names) != len(set(names)):
            raise ValueError("Archive closure failure")
        name_set = set(names)
        if "pack.json" not in name_set or INDEX_NAME not in name_set:
            raise ValueError("Archive closure failure")
        manifest = json.loads(archive.read("pack.json"))
        files = manifest["files"]
        index = json.loads(archive.read(INDEX_NAME))
        if index.get("schema_version") != 1:
            raise ValueError("Unsupported store index schema version")
        index_files = index.get("files")
        if not isinstance(index_files, dict) or set(index_files) != set(files):
            raise ValueError("Store index files do not match the manifest")
        referenced_hashes: set[str] = set()
        for parts in index_files.values():
            for part in parts:
                referenced_hashes.add(part["blob"])
        expected_names = {"pack.json", INDEX_NAME}
        for part_hash in referenced_hashes:
            expected_names.add(BLOB_PREFIX + part_hash + BLOB_SUFFIX)
        if name_set != expected_names:
            raise ValueError("Archive closure failure")

        # One blob can back many parts; hash it against its name only once, but
        # every file's running hash still includes its content.
        verified_blobs: set[str] = set()
        for packed_path in sorted(index_files):
            entry = files[packed_path]
            file_hash = hashlib.sha256()
            file_size = 0
            for part in index_files[packed_path]:
                part_hash = part["blob"]
                part_length = part["bytes"]
                member_name = BLOB_PREFIX + part_hash + BLOB_SUFFIX
                try:
                    data = zstd.decompress(archive.read(member_name))
                except zstd.ZstdError as error:
                    raise ValueError("Archive blob is not a valid zstd frame") from error
                if len(data) != part_length:
                    raise ValueError("Archive size mismatch")
                file_hash.update(data)
                file_size += len(data)
                if part_hash not in verified_blobs:
                    verified_blobs.add(part_hash)
                    if hashlib.sha256(data).hexdigest() != part_hash:
                        raise ValueError("Archive hash mismatch")
            if file_size != entry["bytes"]:
                raise ValueError("Archive size mismatch")
            if file_hash.hexdigest() != entry["sha256"]:
                raise ValueError("Archive hash mismatch")
    return manifest, len(referenced_hashes)


def is_store(archive_path: Path) -> bool:
    """Return True when the zip is a store container (it has the index member)."""
    with zipfile.ZipFile(archive_path) as archive:
        return INDEX_NAME in archive.namelist()


def convert(zip_pack_path: Path, output_path: Path) -> int:
    """Convert a zip-container pack into a store container; return blob count.

    Every files path of the input must already be a zip member. Members are
    extracted to a temporary folder next to output_path, repacked as a store
    container at output_path + ".partial", verified, then renamed into place;
    the temporary folder is always removed. pack.json bytes pass through
    byte-for-byte.
    """
    zip_pack_path = Path(zip_pack_path)
    output_path = Path(output_path)
    if is_store(zip_pack_path):
        raise ValueError("Input pack is already a store container")
    with zipfile.ZipFile(zip_pack_path) as archive:
        member_names = set(archive.namelist())
        if "pack.json" not in member_names:
            raise ValueError("Input pack has no pack.json member")
        manifest_bytes = archive.read("pack.json")
        files = json.loads(manifest_bytes)["files"]
        missing = [name for name in files if name not in member_names]
        if missing:
            raise ValueError("Input pack is missing members: " + ", ".join(sorted(missing)))
        temporary_folder = Path(tempfile.mkdtemp(dir=output_path.parent))
        try:
            sources: dict[str, Path] = {}
            for packed_path in sorted(files):
                extracted = temporary_folder / packed_path
                extracted.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(packed_path) as member, extracted.open("wb") as stream:
                    shutil.copyfileobj(member, stream)
                sources[packed_path] = extracted
            partial_path = output_path.parent / (output_path.name + ".partial")
            blob_count = write_store(partial_path, manifest_bytes, sources)
            read_store(partial_path)
            os.replace(partial_path, output_path)
        finally:
            shutil.rmtree(temporary_folder, ignore_errors=True)
    return blob_count


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)
    convert_parser = subparsers.add_parser(
        "convert", help="convert a zip-container pack into a store container"
    )
    convert_parser.add_argument("zip_pack", type=Path, help="input .mw3pack in zip layout")
    convert_parser.add_argument("output", type=Path, help="store container to write")
    verify_parser = subparsers.add_parser("verify", help="verify a store container")
    verify_parser.add_argument("pack", type=Path, help=".mw3pack to verify")
    args = parser.parse_args(argv)
    if args.command == "convert":
        blob_count = convert(args.zip_pack, args.output)
        pack_path = args.output
    else:
        _manifest, blob_count = read_store(args.pack)
        pack_path = args.pack
    archive_bytes = pack_path.stat().st_size
    print(f"{pack_path.name}: {archive_bytes} bytes, {blob_count} blobs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
