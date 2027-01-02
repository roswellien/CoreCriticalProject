"""The page and its interface, for the home network only.

Every request passes the same checks, in this order: the sender is in the allowed network; the
browser asked for this machine by one of its own names (a foreign site could otherwise point
a name at it); a request that changes something comes from this page; the sender is signed in.
"""

from __future__ import annotations

import collections
import http.server
import ipaddress
import json
import re
import threading
from http import HTTPStatus
from pathlib import Path

import catalogue
from game_server import GameServer, GameServerError
from machine import Machine
from passwords import SHORTEST_PASSWORD, PasswordFile, SignIns
from server_list import ServerList
from server_settings import SettingsError

COOKIE = "mw3_control"
MOST_BODY_BYTES = 64 * 1024
MOST_CONNECTIONS = 64
# So that one computer cannot keep the others from the page.
MOST_CONNECTIONS_FROM_ONE = 16
IDLE_TIMEOUT_S = 20
# A foreign page cannot add a header of its own to a request to this one.
PAGE_HEADER = "X-MW3-Control"
LOCKED_OUT = "Too many wrong tries. Wait 15 minutes."

_PAGE_DIR = Path(__file__).resolve().parent / "page"
_CONTENT_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".ttf": "font/ttf",
    ".png": "image/png",
    ".jpg": "image/jpeg",
    ".txt": "text/plain; charset=utf-8",
}
_SECURITY_HEADERS = {
    "Content-Security-Policy": (
        "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; "
        "font-src 'self'; connect-src 'self'; base-uri 'none'; form-action 'none'; "
        "frame-ancestors 'none'"
    ),
    "X-Content-Type-Options": "nosniff",
    "Referrer-Policy": "no-referrer",
}
_SERVER_PATH = re.compile(r"/api/servers/([a-z0-9-]{1,32})/(log|settings|action)")
# Other programs on this machine share their cookies with this page, whatever is in them. So
# only the own one is looked for.
_COOKIE = re.compile(rf"(?:^|;\s*){COOKIE}=([\w-]+)", re.ASCII)
_PILOT_ID = re.compile(r"[0-9]{1,10}")


class RequestError(Exception):
    def __init__(self, status: HTTPStatus, text: str) -> None:
        super().__init__(text)
        self.status = status


def _load_page_files() -> dict[str, tuple[str, bytes]]:
    """All files of the page by their paths. No other file can ever be asked for."""
    files = {}
    for path in _PAGE_DIR.rglob("*"):
        if path.suffix in _CONTENT_TYPES:
            url_path = "/" + path.relative_to(_PAGE_DIR).as_posix()
            files[url_path] = (_CONTENT_TYPES[path.suffix], path.read_bytes())
    files["/"] = files.pop("/index.html")
    return files


class ControlServer(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(
        self, machine: Machine, password_file: PasswordFile, server_list: ServerList
    ) -> None:
        self.machine = machine
        self.server_list = server_list
        self.password_file = password_file
        self.sign_ins = SignIns(password_file)
        self.page_files = _load_page_files()
        config = machine.config
        names = (config.address, *config.host_names)
        self.allowed_hosts = {f"{name}:{config.port}" for name in names}
        if config.port == 80:  # Browsers leave this one out.
            self.allowed_hosts |= set(names)
        self._connection_lock = threading.Lock()
        self._connections: collections.Counter[str] = collections.Counter()  # by address
        super().__init__((config.address, config.port), _Handler)

    def verify_request(self, request, client_address) -> bool:
        return ipaddress.ip_address(client_address[0]) in self.machine.config.allowed_network

    def process_request(self, request, client_address) -> None:
        address = client_address[0]
        with self._connection_lock:
            is_refused = (
                self._connections.total() >= MOST_CONNECTIONS
                or self._connections[address] >= MOST_CONNECTIONS_FROM_ONE
            )
            if not is_refused:
                self._connections[address] += 1
        if is_refused:
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self._count_end(address)
            raise

    def process_request_thread(self, request, client_address) -> None:
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._count_end(client_address[0])

    def _count_end(self, address: str) -> None:
        with self._connection_lock:
            self._connections[address] -= 1
            if self._connections[address] == 0:
                del self._connections[address]

    def handle_error(self, request, client_address) -> None:
        pass  # A browser that went away. What fails in an answer itself is reported there.


class _Handler(http.server.BaseHTTPRequestHandler):
    server: ControlServer
    protocol_version = "HTTP/1.1"
    timeout = IDLE_TIMEOUT_S

    def version_string(self) -> str:
        return "mw3-control"

    def log_message(self, format: str, *args) -> None:
        pass  # The page asks every two seconds, which would bury the servers' own lines.

    def do_GET(self) -> None:
        self._answer(self._get)

    def do_POST(self) -> None:
        self._answer(self._post)

    def _answer(self, handle) -> None:
        # What a request brings along and nobody reads would be taken for the next request. A
        # foreign page could write one of its own that way. _read_body() allows more requests.
        has_body = "Content-Length" in self.headers or "Transfer-Encoding" in self.headers
        if has_body:
            self.close_connection = True
        try:
            if self.headers.get("Host", "").lower() not in self.server.allowed_hosts:
                raise RequestError(HTTPStatus.MISDIRECTED_REQUEST, "Unknown name of this machine")
            handle()
        except RequestError as error:
            self._send_json({"error": str(error)}, error.status)
        except (GameServerError, SettingsError) as error:
            self._send_json({"error": str(error)}, HTTPStatus.CONFLICT)
        except (ConnectionError, TimeoutError):
            self.close_connection = True
        except Exception as error:  # noqa: BLE001 - one bad request must not go unanswered
            print(f"[page] {self.command} failed: {error!r}", flush=True)
            self._send_json({"error": "Something went wrong."}, HTTPStatus.INTERNAL_SERVER_ERROR)

    def _get(self) -> None:
        if self.path in self.server.page_files:
            content_type, content = self.server.page_files[self.path]
            self._send(content_type, content)
            return
        if self.path == "/api/start":
            self._send_json(self._describe_page())
            return
        self._require_sign_in()
        machine = self.server.machine
        if self.path == "/api/servers":
            self._send_json({"servers": [self._describe(server) for server in machine.servers()]})
            return
        path, _, query = self.path.partition("?")
        match = _SERVER_PATH.fullmatch(path)
        if match and match[2] == "settings":
            self._send_json({"settings": machine.server(match[1]).settings})
        elif match and match[2] == "log":
            count_text = query.removeprefix("after=")
            count = int(count_text) if _PILOT_ID.fullmatch(count_text) else 0
            self._send_json(machine.server(match[1]).log_after(count))
        else:
            raise RequestError(HTTPStatus.NOT_FOUND, "There is nothing here.")

    def _describe(self, server: GameServer) -> dict:
        return server.describe() | {"public_list": self.server.server_list.describe(server.id)}

    def _post(self) -> None:
        body = self._read_body()
        origin = self.headers.get("Origin")
        is_from_here = origin is None or origin.lower() == f"http://{self.headers['Host'].lower()}"
        if not is_from_here or self.headers.get(PAGE_HEADER) != "1":
            raise RequestError(HTTPStatus.FORBIDDEN, "This did not come from the control page.")
        if self.path == "/api/sign-in":
            self._sign_in(body)
            return
        self._require_sign_in()
        machine = self.server.machine
        match = _SERVER_PATH.fullmatch(self.path)
        if self.path == "/api/sign-out":
            self.server.sign_ins.sign_out(self._token())
            self._send_json({}, cookie="")
            return
        if self.path == "/api/servers":
            self._send_json({"id": machine.create().id})
            return
        if match and match[2] == "settings":
            machine.change_settings(match[1], body.get("settings"), body.get("before"))
        elif match and match[2] == "action":
            self._act(match[1], body.get("action"), body.get("value"))
        else:
            raise RequestError(HTTPStatus.NOT_FOUND, "There is nothing here.")
        self._send_json({})

    def _act(self, server_id: str, action: object, value: object) -> None:
        machine = self.server.machine
        server = machine.server(server_id)
        if action == "start":
            server.start()
        elif action == "restart":
            server.restart()
        elif action == "stop":
            server.stop()
        elif action == "remove":
            machine.remove(server_id)
        elif action == "start_round":
            server.send("load")
        elif action == "end_round":
            server.send("unload")
        elif action == "set_public" and isinstance(value, bool):
            server.set_public(value)
        elif action == "next_map" and isinstance(value, str) and value in catalogue.MAP_IDS:
            server.send(f"map {value}")
        elif action == "kick" and _PILOT_ID.fullmatch(str(value)):
            server.send(f"kick {value}")
        else:
            raise RequestError(HTTPStatus.BAD_REQUEST, "This cannot be done.")

    def _describe_page(self) -> dict:
        """What the page needs at first. Before the sign-in it learns next to nothing."""
        config = self.server.machine.config
        start = {
            "title": config.title,
            "is_signed_in": self._is_signed_in(),
            "has_password": self.server.password_file.version() != "",
            "shortest_password": SHORTEST_PASSWORD,
        }
        if start["is_signed_in"]:
            start |= {
                "address": config.address,
                "links": config.links,
                "ports": config.game_ports,
                "maps": catalogue.MAPS,
                "mechs": catalogue.MECHS,
            }
        return start

    def _sign_in(self, body: dict) -> None:
        address = self.client_address[0]
        password = body.get("password")
        if not isinstance(password, str):
            raise RequestError(HTTPStatus.BAD_REQUEST, "The password is missing.")
        if self.server.sign_ins.is_locked_out(address):
            raise RequestError(HTTPStatus.TOO_MANY_REQUESTS, LOCKED_OUT)
        token = self.server.sign_ins.sign_in(address, password)
        if token is not None:
            print(f"[page] signed in from {address}", flush=True)
            self._send_json({}, cookie=token)
            return
        print(f"[page] wrong password from {address}", flush=True)
        if self.server.sign_ins.is_locked_out(address):
            raise RequestError(HTTPStatus.TOO_MANY_REQUESTS, LOCKED_OUT)
        raise RequestError(HTTPStatus.FORBIDDEN, "The password is wrong.")

    def _token(self) -> str:
        match = _COOKIE.search(self.headers.get("Cookie", ""))
        return match[1] if match else ""

    def _is_signed_in(self) -> bool:
        return self.server.sign_ins.is_signed_in(self._token())

    def _require_sign_in(self) -> None:
        if not self._is_signed_in():
            raise RequestError(HTTPStatus.UNAUTHORIZED, "Sign in first.")

    def _read_body(self) -> dict:
        length_text = self.headers.get("Content-Length", "")
        keep_alive = self.headers.get("Connection", "").lower() != "close"
        is_length = length_text.isascii() and length_text.isdigit() and len(length_text) < 10
        if not is_length or int(length_text) > MOST_BODY_BYTES:
            raise RequestError(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, "The request is too long.")
        try:
            content = self.rfile.read(int(length_text))
            is_all_read = "Transfer-Encoding" not in self.headers
            self.close_connection = not (keep_alive and is_all_read)
            body = json.loads(content or b"{}")
        except (ValueError, RecursionError) as error:
            raise RequestError(HTTPStatus.BAD_REQUEST, "This is no JSON.") from error
        if not isinstance(body, dict):
            raise RequestError(HTTPStatus.BAD_REQUEST, "This is no JSON object.")
        return body

    def _send_json(
        self, content: dict, status: HTTPStatus = HTTPStatus.OK, cookie: str | None = None
    ) -> None:
        text = json.dumps(content, ensure_ascii=True)
        self._send("application/json", text.encode("ascii"), status, cookie)

    def _send(
        self,
        content_type: str,
        content: bytes,
        status: HTTPStatus = HTTPStatus.OK,
        cookie: str | None = None,
    ) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(content)))
        # So that a browser never mixes files of two versions of the page.
        self.send_header("Cache-Control", "no-store")
        for name, value in _SECURITY_HEADERS.items():
            self.send_header(name, value)
        if cookie is not None:
            lifetime = "" if cookie else "; Max-Age=0"
            self.send_header(
                "Set-Cookie", f"{COOKIE}={cookie}; Path=/; HttpOnly; SameSite=Strict{lifetime}"
            )
        if self.close_connection:
            self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(content)
