"""Tells the public server list (website/functions/api/servers) which game servers run here.

Only for the servers whose operator switched that on. Nothing here ever holds up a game server
or the page: all of it happens in a thread of its own, and what fails is tried again later.
"""

from __future__ import annotations

import contextlib
import http.client
import ipaddress
import json
import os
import re
import secrets
import socket
import struct
import threading
import time
import urllib.parse
from pathlib import Path

import catalogue

REPORT_EVERY_S = 60
# After a change, such as the next map. The list takes only some of these a day.
LEAST_BETWEEN_REPORTS_S = 15
# The list forgets a machine after this time by itself.
LIST_FORGETS_AFTER_S = 150
LOOK_EVERY_S = 3
ANSWER_TIMEOUT_S = 5
# The machine waits for this program when it goes down, and the game servers need time too.
SHUTDOWN_TIMEOUT_S = 4
_MOST_ANSWER_BYTES = 4096

# The game's own search for servers (net_enet.cpp). A shorter question gets no answer.
_QUESTION = b"MW3R?".ljust(128, b"\0")
_ANSWER_START = b"MW3R!"
_QUESTION_TIMEOUT_S = 1
_QUESTION_TRIES = 3

_HOME_NETWORKS = [
    ipaddress.IPv4Network(network) for network in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")
]
_MAP_NAMES = {game_map["id"]: game_map["name"] for game_map in catalogue.MAPS}


def _read_answer(data: bytes) -> dict:
    """What a game server tells everybody who searches. Raises if it is something else."""
    if not data.startswith(_ANSWER_START):
        raise ValueError("not an answer")
    protocol, port, name_length = struct.unpack_from("<IHI", data, len(_ANSWER_START))
    name_at = len(_ANSWER_START) + struct.calcsize("<IHI")
    name = data[name_at : name_at + name_length].decode("utf-8", errors="ignore")
    numbers = struct.unpack_from("<6I", data, name_at + name_length)
    players, max_players, _, game_version, _, _ = numbers
    return {
        "name": name,
        "port": port,
        "protocol": protocol,
        "game_version": game_version,
        "players": min(players, max_players),
        "max_players": max_players,
    }


def ask_game_server(address: str, port: int, stop_wanted: threading.Event) -> dict | None:
    """Asks like a game that searches. None if there is no answer."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as asker:
        asker.settimeout(_QUESTION_TIMEOUT_S)
        try:
            asker.bind((address, 0))
            asker.connect((address, port))
        except OSError:
            return None
        for _ in range(_QUESTION_TRIES):
            if stop_wanted.is_set():
                return None
            try:
                asker.send(_QUESTION)
                return _read_answer(asker.recv(2048))
            except (OSError, ValueError, struct.error):
                continue
    return None


def _read_or_make_secret(path: Path) -> str:
    """Proves to the list that later reports come from the same machine."""
    try:
        secret = path.read_text(encoding="ascii", errors="replace").strip()
        if re.fullmatch("[0-9a-f]{64}", secret):
            return secret
        path.unlink()
    except FileNotFoundError:
        pass
    secret = secrets.token_hex(32)
    # Only the account of the servers may read it.
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "w", encoding="ascii") as file:
        file.write(secret)
    return secret


def _state(server: dict) -> str:
    if server["phase"] != "lobby":
        return "playing"
    return "lobby" if server["player_count"] > 0 else "waiting"


def _map_name(server: dict) -> str:
    """In the lobby it is the one that comes next."""
    map_id = server["next_map"] if server["phase"] == "lobby" else server["map"]
    return _MAP_NAMES.get(map_id, "")


class ServerList:
    """Keeps the public list up to date about this machine."""

    def __init__(self, machine, url: str) -> None:
        self._machine = machine
        self._url = urllib.parse.urlsplit(url)
        address = ipaddress.IPv4Address(machine.config.address)
        # Players in the same home network get this one from the list.
        is_at_home = any(address in network for network in _HOME_NETWORKS)
        self._local_address = str(address) if is_at_home else None
        self._secret_path = machine.config.data_dir / "server-list-secret"
        self._stop_wanted = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._lock = threading.Lock()
        self._problem = ""
        self._listed_ids: set[str] = set()
        self._silent_ids: set[str] = set()  # public ones that did not answer
        self._reported_at = float("-inf")  # the last try
        self._accepted_at = float("-inf")
        self._reported_key: object = ()

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        """Takes the servers off the list, if that works quickly. Never raises."""
        self._stop_wanted.set()
        if self._thread.is_alive():
            self._thread.join(ANSWER_TIMEOUT_S + 2 * _QUESTION_TIMEOUT_S)
        # If it still runs, it may be talking to the list. The list forgets the servers by itself.
        if self._thread.is_alive() or not self._is_on_the_list():
            return
        try:
            if not self._send([], SHUTDOWN_TIMEOUT_S):
                with self._lock:
                    self._listed_ids = set()
        except Exception as error:  # noqa: BLE001 - the game servers still have to be stopped
            _log(repr(error))

    def describe(self, server_id: str) -> dict:
        """For the page: whether the list has this server, and else why not."""
        with self._lock:
            is_listed = server_id in self._listed_ids and self._is_on_the_list()
            problem = self._problem
            if not problem and server_id in self._silent_ids:
                problem = "The game server does not answer."
            return {"is_listed": is_listed, "problem": problem}

    def _is_on_the_list(self) -> bool:
        is_known = time.monotonic() - self._accepted_at < LIST_FORGETS_AFTER_S
        return bool(self._listed_ids) and is_known

    def _run(self) -> None:
        while not self._stop_wanted.wait(LOOK_EVERY_S):
            try:
                self._look()
            except Exception as error:  # noqa: BLE001 - it must go on for the next time
                self._set_problem("Something went wrong here.")
                _log(repr(error))

    def _public_servers(self) -> list[dict]:
        described = [server.describe() for server in self._machine.servers()]
        return [one for one in described if one["is_public"] and one["state"] == "running"]

    def _look(self) -> None:
        public = self._public_servers()
        if not public and not self._is_on_the_list():
            self._set_problem("")
            self._reported_key = ()
            with self._lock:
                self._silent_ids = set()
            return
        # Players come and go too often to report each of them at once.
        key = [
            (one["id"], one["name"], one["port"], one["max_players"], _map_name(one), _state(one))
            for one in public
        ]
        waited = time.monotonic() - self._reported_at
        is_due = waited >= (
            REPORT_EVERY_S if key == self._reported_key else LEAST_BETWEEN_REPORTS_S
        )
        if not is_due:
            return
        self._reported_key = key
        self._report(public)

    def _entry(self, server: dict) -> dict | None:
        address = self._machine.config.address
        answer = ask_game_server(address, server["port"], self._stop_wanted)
        if answer is None:
            return None
        return answer | {
            "key": server["id"],
            "local_address": self._local_address,
            "map": _map_name(server),
            "state": _state(server),
        }

    def _report(self, servers: list[dict]) -> None:
        entries = [entry for server in servers if (entry := self._entry(server)) is not None]
        self._reported_at = time.monotonic()
        if self._stop_wanted.is_set():
            return
        # Asking takes a while. Meanwhile somebody may have switched one off the list, or even
        # given its port to a server that is not public.
        still_public = {(one["id"], one["port"]) for one in self._public_servers()}
        entries = [entry for entry in entries if (entry["key"], entry["port"]) in still_public]
        answered_ids = {entry["key"] for entry in entries}
        with self._lock:
            self._silent_ids = {
                server["id"] for server in servers if (server["id"], server["port"]) in still_public
            } - answered_ids
        if len(entries) < len(servers):
            self._reported_key = ()  # Not everything is told yet, so the next report comes soon.
        if not entries and not self._is_on_the_list():
            self._set_problem("")
            return
        reason = self._send(entries, ANSWER_TIMEOUT_S)
        if reason == "too_soon":
            # Such as right after this program was started again. Soon it will be welcome.
            self._reported_key = ()
            return
        if not reason:
            with self._lock:
                self._accepted_at = time.monotonic()
                self._listed_ids = answered_ids
        self._set_problem(_explain(reason))

    def _set_problem(self, problem: str) -> None:
        with self._lock:
            is_new = problem != self._problem
            self._problem = problem
        if is_new:
            _log(problem or "All is well.")

    def _send(self, entries: list[dict], timeout_s: float) -> str:
        """Returns the list's word for what went wrong, or nothing."""
        secret = _read_or_make_secret(self._secret_path)
        message = json.dumps({"format": 1, "secret": secret, "servers": entries})
        # From the address of the game servers, which also makes it IPv4, as the game needs it:
        # the list takes the players' way to this machine from this very connection.
        request = _Request(self._url, self._machine.config.address, message, timeout_s)
        return request.outcome(timeout_s)


class _Request:
    """One report on its way. In a thread of its own, as only that gives it a time limit: the
    timeout of a connection starts again with every byte, and looking up a name has none."""

    def __init__(
        self, url: urllib.parse.SplitResult, source: str, message: str, timeout_s: float
    ) -> None:
        self._outcome = "unreachable"
        self._is_given_up = False
        self._lock = threading.Lock()
        is_secure = url.scheme == "https"
        kind = http.client.HTTPSConnection if is_secure else http.client.HTTPConnection
        self._connection = kind(url.netloc, timeout=timeout_s, source_address=(source, 0))
        arguments = (url.path, message.encode("ascii"))
        self._thread = threading.Thread(target=self._run, args=arguments, daemon=True)
        self._thread.start()

    def outcome(self, timeout_s: float) -> str:
        self._thread.join(timeout_s)
        if not self._thread.is_alive():
            return self._outcome
        _log("no connection: it takes too long")
        # Ends what the thread still waits for. Without a connection yet, it ends by itself.
        with self._lock, contextlib.suppress(OSError, AttributeError):
            self._is_given_up = True
            self._connection.sock.shutdown(socket.SHUT_RDWR)
        return "unreachable"

    def _run(self, path: str, body: bytes) -> None:
        headers = {"Content-Type": "application/json", "User-Agent": "CoreCritical-ServerManager"}
        try:
            self._connection.connect()
            with self._lock:
                # By now the report may be wrong, such as when a server was switched off the list.
                if self._is_given_up:
                    return
            self._connection.request("POST", path, body, headers)
            response = self._connection.getresponse()
            if response.status == 200:
                self._outcome = ""
            else:
                self._outcome = _reason_in(response.read(_MOST_ANSWER_BYTES), response.status)
        # ValueError: a strange answer can break http.client in such ways too.
        except (OSError, ValueError, http.client.HTTPException) as error:
            _log(f"no connection: {error!r}")
        finally:
            self._connection.close()


def _reason_in(answer: bytes, status: int) -> str:
    unknown = f"error {status}"
    try:
        return str(json.loads(answer)["error"]) or unknown
    except (ValueError, KeyError, TypeError, RecursionError):
        return unknown


def _log(text: str) -> None:
    # Without a journal it goes on all the same.
    with contextlib.suppress(OSError):
        print(f"[server list] {text}", flush=True)


def _explain(reason: str) -> str:
    if not reason:
        return ""
    explanations = {
        "unreachable": "The list cannot be reached.",
        "full": "The list has no room for another machine.",
        "blocked": "The list does not take servers from this address.",
        "invalid": "The list does not understand this version of the server manager.",
        "needs_ipv4": "This machine reaches the list without an IPv4 address.",
        "unavailable": "The list is not available at the moment.",
    }
    return explanations.get(reason, "The list did not accept the report.")
