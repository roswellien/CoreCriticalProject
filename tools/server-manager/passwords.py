"""The page's one password, its sign-ins and the limit on wrong tries."""

from __future__ import annotations

import hashlib
import hmac
import json
import os
import secrets
import threading
import time
from pathlib import Path

SHORTEST_PASSWORD = 10
LONGEST_PASSWORD = 200
# These make one try take about 50 ms and 16 MiB, so that guessing is slow.
_SCRYPT = {"n": 2**14, "r": 8, "p": 1}

SIGN_IN_LASTS_S = 12 * 3600  # since it was last used
MOST_SIGN_INS = 50
MOST_WRONG_TRIES = 5
WRONG_TRIES_COUNT_FOR_S = 15 * 60


def _digest(password: str, salt: bytes) -> bytes:
    return hashlib.scrypt(password.encode("utf-8"), salt=salt, **_SCRYPT)


class PasswordFile:
    """Holds a salted hash, never the password itself."""

    def __init__(self, path: Path) -> None:
        self._path = path
        # One try at a time, or many at once would take up the machine.
        self._lock = threading.Lock()

    def set(self, password: str) -> None:
        if not SHORTEST_PASSWORD <= len(password) <= LONGEST_PASSWORD:
            raise ValueError(f"The password needs at least {SHORTEST_PASSWORD} characters.")
        salt = secrets.token_bytes(16)
        content = {"salt": salt.hex(), "hash": _digest(password, salt).hex()}
        new_path = self._path.with_suffix(".new")
        new_path.unlink(missing_ok=True)
        # Only the account of the servers may read it.
        descriptor = os.open(new_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(descriptor, "w", encoding="utf-8") as file:
            json.dump(content, file)
        os.replace(new_path, self._path)

    def version(self) -> str:
        """Changes with every new password; empty if there is none yet."""
        try:
            return json.loads(self._path.read_text(encoding="utf-8"))["salt"]
        except FileNotFoundError:
            return ""

    def matches(self, password: str) -> bool:
        if len(password) > LONGEST_PASSWORD:
            return False
        try:
            content = json.loads(self._path.read_text(encoding="utf-8"))
            with self._lock:
                digest = _digest(password, bytes.fromhex(content["salt"]))
        except (FileNotFoundError, UnicodeEncodeError):
            return False
        return hmac.compare_digest(digest, bytes.fromhex(content["hash"]))


class SignIns:
    """Who is signed in. Kept in memory only: after a restart everybody signs in again."""

    def __init__(self, password_file: PasswordFile) -> None:
        self._password_file = password_file
        self._lock = threading.Lock()
        self._sign_ins: dict[str, tuple[float, str]] = {}  # token: last use, password version
        self._wrong_tries: dict[str, list[float]] = {}  # by the sender's address

    def is_locked_out(self, address: str) -> bool:
        with self._lock:
            return len(self._recent_wrong_tries(address)) >= MOST_WRONG_TRIES

    def sign_in(self, address: str, password: str) -> str | None:
        """The token of a new sign-in, or nothing if the password is wrong."""
        with self._lock:
            tries = self._recent_wrong_tries(address)
            if len(tries) >= MOST_WRONG_TRIES:
                return None
            # Counted before the slow check, so that tries at the same time all count.
            tries.append(time.monotonic())
            self._wrong_tries[address] = tries
        version = self._password_file.version()
        if not self._password_file.matches(password):
            return None
        token = secrets.token_urlsafe(32)
        with self._lock:
            self._wrong_tries.pop(address, None)
            while len(self._sign_ins) >= MOST_SIGN_INS:
                oldest = min(self._sign_ins, key=lambda known: self._sign_ins[known][0])
                del self._sign_ins[oldest]
            self._sign_ins[token] = (time.monotonic(), version)
        return token

    def is_signed_in(self, token: str) -> bool:
        version = self._password_file.version()
        now = time.monotonic()
        with self._lock:
            last_used, used_version = self._sign_ins.get(token, (0.0, ""))
            is_valid = (
                token in self._sign_ins
                and now - last_used < SIGN_IN_LASTS_S
                and used_version == version
            )
            if is_valid:
                self._sign_ins[token] = (now, version)
            else:
                self._sign_ins.pop(token, None)
            return is_valid

    def sign_out(self, token: str) -> None:
        with self._lock:
            self._sign_ins.pop(token, None)

    def _recent_wrong_tries(self, address: str) -> list[float]:
        since = time.monotonic() - WRONG_TRIES_COUNT_FOR_S
        recent = [moment for moment in self._wrong_tries.get(address, []) if moment > since]
        if not recent:
            self._wrong_tries.pop(address, None)
        return recent
