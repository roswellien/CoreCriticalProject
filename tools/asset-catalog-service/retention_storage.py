"""Private archive adapter and conditional retention operations.

The caller must supply an authorized client and configured private SSH destination.
No credentials, deployed service, or deletion capability is assumed.
"""
from __future__ import annotations

import dataclasses
import datetime as dt
import hashlib
import json
import re
import shlex
import subprocess
import uuid
from contextlib import contextmanager
from typing import Any, Callable, Iterable, Mapping

from release_retention import (BUCKET, Artifact, Decision, ObjectIdentity,
                               RetentionError, digest, require, safe_key,
                               strict_json)

LOCK_KEY = "_checks/playtest-publication-lock.json"


def status_code(exc: BaseException) -> int | None:
    response = getattr(exc, "response", {})
    if isinstance(response, dict):
        return response.get("ResponseMetadata", {}).get("HTTPStatusCode")
    return None


def identity(key: str, data: Mapping[str, Any]) -> ObjectIdentity:
    modified = data["LastModified"]
    if isinstance(modified, dt.datetime):
        modified = modified.isoformat()
    return ObjectIdentity(key, data.get("ContentLength", data.get("Size")),
                          data["ETag"].strip('"'), modified)


def inventory(client: Any) -> list[ObjectIdentity]:
    objects = []
    tokens = set()
    token = None
    while True:
        args = {"Bucket": BUCKET, "MaxKeys": 1000}
        if token:
            args["ContinuationToken"] = token
        response = client.list_objects_v2(**args)
        require(isinstance(response.get("Contents", []), list), "Invalid inventory page")
        for item in response.get("Contents", []):
            objects.append(identity(item["Key"], item))
        if not response.get("IsTruncated"):
            break
        token = response.get("NextContinuationToken")
        require(isinstance(token, str) and token and token not in tokens,
                "Incomplete or repeated inventory page")
        tokens.add(token)
        require(len(tokens) < 1000, "Inventory exceeds bounded page limit")
    return objects


def head(client: Any, key: str) -> ObjectIdentity | None:
    try:
        return identity(key, client.head_object(Bucket=BUCKET, Key=safe_key(key)))
    except Exception as exc:
        if status_code(exc) == 404:
            return None
        raise


def read_object(client: Any, key: str, maximum: int = 2 * 1024 * 1024) -> tuple[bytes, str]:
    response = client.get_object(Bucket=BUCKET, Key=safe_key(key))
    stream = response["Body"]
    try:
        data = stream.read(maximum + 1)
    finally:
        stream.close()
    require(len(data) <= maximum and isinstance(response.get("ETag"), str),
            "Object missing bounded readback identity")
    return data, response["ETag"]


def expect_precondition(operation: Callable[[], Any]) -> None:
    try:
        operation()
    except Exception as exc:
        require(status_code(exc) == 412, "Conditional capability did not return 412")
    else:
        raise RetentionError("Conditional capability unexpectedly succeeded")


def probe_capability(client: Any) -> None:
    """Use only a random scratch key. No production artifact can be affected."""
    key = "_checks/retention-capability-" + uuid.uuid4().hex + ".txt"
    created = False
    try:
        client.put_object(Bucket=BUCKET, Key=key, Body=b"initial", IfNoneMatch="*")
        created = True
        before, etag = read_object(client, key)
        require(before == b"initial", "Scratch readback mismatch")
        expect_precondition(lambda: client.put_object(Bucket=BUCKET, Key=key, Body=b"wrong",
                                                      IfNoneMatch="*"))
        wrong = '"00000000000000000000000000000000"'
        expect_precondition(lambda: client.put_object(Bucket=BUCKET, Key=key, Body=b"wrong",
                                                      IfMatch=wrong))
        expect_precondition(lambda: client.delete_object(Bucket=BUCKET, Key=key, IfMatch=wrong))
        require(read_object(client, key) == (before, etag), "Scratch changed on wrong condition")
        client.put_object(Bucket=BUCKET, Key=key, Body=b"verified", IfMatch=etag)
        body, current = read_object(client, key)
        require(body == b"verified", "Correct scratch condition failed")
        client.delete_object(Bucket=BUCKET, Key=key, IfMatch=current)
        require(head(client, key) is None, "Scratch still present after conditional delete")
    finally:
        # Cleanup only the random key created by this probe; never a real artifact.
        remaining = head(client, key) if created else None
        if remaining is not None:
            try:
                client.delete_object(Bucket=BUCKET, Key=key, IfMatch='"'+remaining.etag+'"')
            except Exception:
                # Do not fall back to an unguarded deletion.
                raise RetentionError("Scratch cleanup requires maintainer attention")
            require(head(client, key) is None, "Scratch cleanup not verified")


class PublisherLock:
    """Advisory lock with conditional storage semantics and explicit ownership."""
    def __init__(self, client: Any):
        self.client = client
        self.body = json.dumps({"owner": uuid.uuid4().hex}).encode()
        self.etag: str | None = None

    def acquire(self) -> None:
        self.client.put_object(Bucket=BUCKET, Key=LOCK_KEY, Body=self.body, IfNoneMatch="*")
        data, etag = read_object(self.client, LOCK_KEY)
        require(data == self.body, "Publication lock acquisition not verified")
        self.etag = etag

    def assert_held(self) -> None:
        require(self.etag is not None, "Publication lock not held")
        require(read_object(self.client, LOCK_KEY) == (self.body, self.etag),
                "Publication lock no longer owned")

    def release(self) -> None:
        self.assert_held()
        self.client.delete_object(Bucket=BUCKET, Key=LOCK_KEY, IfMatch=self.etag)
        require(head(self.client, LOCK_KEY) is None, "Publication lock release unverified")
        self.etag = None

    @contextmanager
    def held(self):
        self.acquire()
        try:
            yield self.assert_held
        finally:
            self.release()


@dataclasses.dataclass(frozen=True)
class ArchiveReceipt:
    source: ObjectIdentity
    sha256: str
    destination: str


class SshArchive:
    """Archive below an existing owner-only directory on a configured internal host."""
    def __init__(self, host: str, root: str, indexes: Iterable[str] = ()):
        require(bool(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]*", host)),
                "Unsafe SSH host alias")
        require(root.startswith("/") and root != "/" and not root.endswith("/"),
                "Archive root must be an absolute directory")
        safe_key(root[1:])
        self.host = host
        self.root = root
        self.indexes = tuple(safe_key(name) for name in indexes)

    def run(self, command: str, input_data: bytes | None = None) -> bytes:
        try:
            result = subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                                     self.host, command], input=input_data, capture_output=True,
                                    timeout=1800, check=True)
            return result.stdout
        except (OSError, subprocess.SubprocessError) as exc:
            raise RetentionError("Private archive host command failed") from exc

    def paths(self, key: str) -> tuple[str, str]:
        safe_key(key)
        target = self.root + "/" + key
        return target, target + ".receipt.json"

    def ensure_directory(self, key: str) -> str:
        target, _ = self.paths(key)
        q = shlex.quote
        # Verify realpaths before creating any child. Never follow a symlink to
        # another share or directory, even if it is inside the configured root.
        root = q(self.root)
        commands = ["set -eu", "umask 077",
                    f'test "$(realpath -e -- {root})" = {root}',
                    f'test "$(stat -c %a -- {root})" = 700']
        parent = self.root
        for component in key.split("/")[:-1]:
            parent += "/" + component
            qp = q(parent)
            commands += [f'if test ! -e {qp}; then mkdir -m 700 -- {qp}; fi',
                         f"test ! -L {qp}",
                         f'test "$(realpath -e -- {qp})" = {qp}',
                         f'test "$(stat -c %a -- {qp})" = 700']
        self.run("; ".join(commands))
        return target

    def file_identity(self, path: str) -> tuple[int, str]:
        q = shlex.quote(path)
        result = self.run(f'test -f {q} && test ! -L {q} && '
                          f'test "$(realpath -e -- {q})" = {q} && '
                          f'stat -c %s -- {q} && sha256sum -- {q}').decode().splitlines()
        require(len(result) == 2, "Unexpected archive hash response")
        return int(result[0]), digest(result[1].split()[0])

    def verify(self, original: ObjectIdentity, item: Artifact) -> ArchiveReceipt:
        target, receipt = self.paths(original.key)
        self.ensure_directory(original.key)
        q = shlex.quote(receipt)
        data = strict_json(self.run(f'test -f {q} && test ! -L {q} && '
                                    f'test "$(realpath -e -- {q})" = {q} && cat -- {q}'))
        expected = {"source": dataclasses.asdict(original), "sha256": item.sha256,
                    "destination": target}
        require(data == expected, "Archive receipt does not match immutable source")
        require(self.file_identity(target) == (original.size, item.sha256),
                "Archived artifact checksum/size mismatch")
        # A successful readback can come from the filesystem cache. Flush the
        # filesystem containing both archive and receipt before authorizing
        # retirement, including the new directory entries.
        self.run(f"sync -f -- {shlex.quote(target)} {q}")
        return ArchiveReceipt(original, item.sha256, target)

    def import_verified_index(self, client: Any, original: ObjectIdentity,
                              item: Artifact) -> ArchiveReceipt:
        """Adopt previously archived bytes only with matching exact audit evidence."""
        target, receipt = self.paths(original.key)
        quote = shlex.quote
        matches = []
        for name in self.indexes:
            path = self.root + "/" + name
            q = quote(path)
            raw = self.run(f'test -f {q} && test ! -L {q} && '
                           f'test "$(realpath -e -- {q})" = {q} && cat -- {q}')
            require(len(raw) <= 4 * 1024 * 1024, "Archive index exceeds bound")
            records = strict_json(raw)
            require(isinstance(records, list), "Invalid historical archive index")
            matches.extend(record for record in records if record.get("key") == original.key)
        require(len(matches) == 1, "Existing artifact lacks unique verified historical receipt")
        record = matches[0]
        require(record.get("bytes") == original.size and record.get("etag") == original.etag
                and record.get("sha256") == item.sha256 and record.get("path") == target,
                "Historical archive receipt conflicts with current source identity")
        require(head(client, original.key) == original and
                self.file_identity(target) == (original.size, item.sha256),
                "Existing archive source or destination changed")
        record = {"source": dataclasses.asdict(original), "sha256": item.sha256,
                  "destination": target}
        temporary = receipt + ".partial-" + uuid.uuid4().hex
        try:
            self.run(f"umask 077; set -C; cat > {quote(temporary)} && "
                     f"test ! -e {quote(receipt)} && test ! -L {quote(receipt)} && "
                     f"mv -n -- {quote(temporary)} {quote(receipt)} && "
                     f"test ! -e {quote(temporary)}", json.dumps(record).encode())
            return self.verify(original, item)
        finally:
            self.run(f"rm -f -- {quote(temporary)}")
    def ensure(self, client: Any, original: ObjectIdentity, item: Artifact) -> ArchiveReceipt:
        require(item.key == original.key and item.size == original.size,
                "Archive requires an exact known artifact")
        target = self.ensure_directory(original.key)
        target, receipt = self.paths(original.key)
        quote = shlex.quote
        exists = self.run(f'if test -e {quote(target)} || test -L {quote(target)} || '
                          f'test -e {quote(receipt)} || test -L {quote(receipt)}; '
                          'then printf yes; else printf no; fi')
        if exists == b"yes":
            sidecar = self.run(f'if test -e {quote(receipt)} || test -L {quote(receipt)}; '
                               'then printf yes; else printf no; fi')
            if sidecar == b"yes":
                return self.verify(original, item)
            require(sidecar == b"no", "Unexpected archive sidecar state")
            return self.import_verified_index(client, original, item)
        require(exists == b"no" and head(client, original.key) == original,
                "Source changed before archive")
        partial = target + ".partial-" + uuid.uuid4().hex
        receipt_partial = receipt + ".partial-" + uuid.uuid4().hex
        response = client.get_object(Bucket=BUCKET, Key=original.key,
                                     IfMatch='"'+original.etag+'"')
        stream = response["Body"]
        process = None
        hasher = hashlib.sha256()
        count = 0
        try:
            require(identity(original.key, response) == original, "Source identity mismatch")
            command = f"umask 077; set -C; cat > {quote(partial)}"
            process = subprocess.Popen(["ssh", "-o", "BatchMode=yes", "-o",
                                        "ConnectTimeout=10", self.host, command],
                                       stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL)
            assert process.stdin is not None
            while True:
                chunk = stream.read(4 * 1024 * 1024)
                if not chunk:
                    break
                count += len(chunk)
                require(count <= original.size, "Source exceeded expected byte count")
                hasher.update(chunk)
                process.stdin.write(chunk)
            process.stdin.close()
            require(process.wait(timeout=1800) == 0, "Private archive stream failed")
            require(count == original.size and hasher.hexdigest() == item.sha256,
                    "Source digest or size mismatch")
            require(head(client, original.key) == original, "Source changed during archive")
            require(self.file_identity(partial) == (original.size, item.sha256),
                    "Temporary archive digest mismatch")
            self.run(f"test ! -e {quote(target)} && test ! -L {quote(target)} && "
                     f"mv -n -- {quote(partial)} {quote(target)} && test ! -e {quote(partial)}")
            require(self.file_identity(target) == (original.size, item.sha256),
                    "Final archive digest mismatch")
            record = {"source": dataclasses.asdict(original), "sha256": item.sha256,
                      "destination": target}
            self.run(f"umask 077; set -C; cat > {quote(receipt_partial)} && "
                     f"test ! -e {quote(receipt)} && test ! -L {quote(receipt)} && "
                     f"mv -n -- {quote(receipt_partial)} {quote(receipt)} && "
                     f"test ! -e {quote(receipt_partial)}", json.dumps(record).encode())
            return self.verify(original, item)
        finally:
            stream.close()
            if process and process.poll() is None:
                process.kill()
                process.wait()
            self.run(f"rm -f -- {quote(partial)} {quote(receipt_partial)}")


class FamilyArchive:
    """Route both artifact families to separately configured private roots."""

    def __init__(self, assets: SshArchive, releases: SshArchive):
        self.assets = assets
        self.releases = releases

    def _archive(self, item: Artifact) -> SshArchive:
        return self.assets if item.family[0] == "pack" else self.releases

    def ensure(self, client: Any, original: ObjectIdentity, item: Artifact) -> ArchiveReceipt:
        return self._archive(item).ensure(client, original, item)

    def verify(self, original: ObjectIdentity, item: Artifact) -> ArchiveReceipt:
        return self._archive(item).verify(original, item)


def retire_objects(client: Any, initial: Decision,
                   artifacts: Mapping[str, Artifact], archive: Any,
                   refresh: Callable[[], Decision], assert_lock: Callable[[], None]) -> tuple[str, ...]:
    """Re-evaluate under the lock before each conditional deletion."""
    removed = []
    for requested in initial.retire:
        assert_lock()
        fresh = refresh()
        eligible = {item.key: item for item in fresh.retire}
        if eligible.get(requested.key) != requested:
            continue
        item = artifacts.get(requested.key)
        require(item is not None, "Retirement lacks exact known artifact")
        archive.verify(requested, item)
        assert_lock()
        # Archive hashing can take long enough for a feed to change. Recheck.
        final = refresh()
        if requested not in final.retire or head(client, requested.key) != requested:
            continue
        assert_lock()
        client.delete_object(Bucket=BUCKET, Key=requested.key,
                             IfMatch='"' + requested.etag + '"')
        require(head(client, requested.key) is None, "Conditional removal not verified")
        removed.append(requested.key)
    return tuple(removed)
