"""Tests of the server manager, with a stand-in for the game server.

  python -m unittest test_server_manager      (in this folder)

With MW3SERVER set to a real mw3server, its --check-config is asked about the lists, too.
"""

from __future__ import annotations

import contextlib
import http.client
import http.server
import io
import json
import os
import socket
import struct
import sys
import tempfile
import threading
import time
import tomllib
import unittest
from pathlib import Path
from unittest import mock

import catalogue
import game_server
import passwords
import server_list
import server_settings
import web
from game_server import GameServer, GameServerError, Status
from machine import ConfigError, Machine, read_config
from server_list import ServerList

HERE = Path(__file__).resolve().parent
PASSWORD = "correct horse battery"


def make_program(folder: Path) -> Path:
    """A program file that runs fake_mw3server.py."""
    fake = HERE / "fake_mw3server.py"
    if os.name == "nt":
        program = folder / "mw3server.cmd"
        program.write_text(f'@"{sys.executable}" "{fake}" %*\n')
    else:
        program = folder / "mw3server"
        program.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{fake}" "$@"\n')
        program.chmod(0o755)
    return program


def free_port() -> int:
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def wait_until(condition, timeout_s: float = 15) -> None:
    deadline = time.monotonic() + timeout_s
    while not condition():
        if time.monotonic() > deadline:
            raise AssertionError("waited too long")
        time.sleep(0.02)


class MachineTestCase(unittest.TestCase):
    """Gives each test a machine with an empty folder."""

    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.folder = Path(temporary.name)
        self.config = self.write_config()
        self.machine = Machine(self.config)
        # What the servers print goes to the journal of the machine, not into the test's output.
        output = contextlib.redirect_stdout(io.StringIO())
        output.__enter__()
        self.addCleanup(output.__exit__, None, None, None)
        self.addCleanup(lambda: self.machine.stop_all())

    def write_config(self, **changes):
        settings = {
            "title": "Testbox",
            "address": "127.0.0.1",
            "port": free_port(),
            "allowed_network": "127.0.0.0/8",
            "program": make_program(self.folder).name,
            "game_dir": "game",
            "data_dir": "data",
            "game_ports": [27930, 27940, 27941],
            "host_names": ["Testbox"],
        } | changes
        path = self.folder / "machine.toml"
        lines = [f"{key} = {json.dumps(value)}" for key, value in settings.items()]
        path.write_text("\n".join(lines), encoding="utf-8")
        return read_config(path)

    def start_server(self, name: str = "Test") -> GameServer:
        server = self.machine.create()
        self.rename(server, name)
        server.start()
        return server

    def rename(self, server: GameServer, name: str) -> None:
        settings = server_settings.merge(server.settings)
        settings["server"]["name"] = name
        self.machine.change_settings(server.id, settings)


class SettingsTest(MachineTestCase):
    def test_file_says_what_was_set(self) -> None:
        name = 'A "b" \\ \t ü 🤖 \x7f'
        given = {"server": {"name": name}, "maps": {"rotation": ["c1mp1", "c1mp1"]}}
        settings = server_settings.merge(given)
        text = server_settings.to_toml(settings, "10.0.0.1", "C:\\game")
        content = tomllib.loads(text)
        self.assertEqual(content["server"]["name"], name)
        self.assertEqual(content["server"]["address"], "10.0.0.1")
        self.assertEqual(content["server"]["game_dir"], "C:\\game")
        self.assertEqual(content["maps"]["rotation"], ["c1mp1", "c1mp1"])
        path = self.folder / "server.toml"
        path.write_text(text, encoding="utf-8")
        self.assertEqual(server_settings.read(path), settings)

    def test_reads_files_written_by_hand(self) -> None:
        path = self.folder / "server.toml"
        text = '\ufeff[server]\naddress = "1.2.3.4"\n[rules]\ngame_type = "free-for-all"\n'
        text += '[mechs]\nstock_variants = ["Mad Cat: Primary", "thor:alternate b"]\n'
        path.write_text(text, encoding="utf-8")
        variants = server_settings.read(path)["mechs"]["stock_variants"]
        self.assertEqual(variants, ["Madcat: Primary", "Thor: Alternate B"])

    def test_refuses_what_it_does_not_know(self) -> None:
        for given in (
            None,
            [],
            {"server": []},
            {"other": {}},
            {"server": {"address": "0.0.0.0"}},
            {"server": {"game_dir": "/etc"}},
            {"server": {"port": "27930"}},
            {"server": {"port": True}},
            {"server": {"max_players": 2.5}},
            {"start": {"automatic": 1}},
            {"maps": {"rotation": []}},
            {"maps": {"rotation": ["c9mp9"]}},
            {"maps": {"rotation": [["c1mp1"]]}},
            {"mechs": {"stock_variants": "none"}},
            {"mechs": {"stock_variants": ["Timber Wolf: Primary"]}},
        ):
            with self.subTest(given=given), self.assertRaises(server_settings.SettingsError):
                server_settings.merge(given)

    def test_keeps_the_old_file_if_the_server_refuses_the_new_one(self) -> None:
        server = self.machine.create()
        before = server.settings_path.read_bytes()
        settings = server_settings.merge(server.settings)
        settings["server"]["max_players"] = 99
        with self.assertRaisesRegex(server_settings.SettingsError, "must be from 2 to 8"):
            self.machine.change_settings(server.id, settings)
        self.assertEqual(server.settings_path.read_bytes(), before)
        self.assertEqual(server.settings["server"]["max_players"], 8)
        self.rename(server, "New")
        self.assertEqual((server.folder / "server.toml.bak").read_bytes(), before)
        self.assertEqual([path.name for path in server.folder.glob("*.new")], [])

    def test_name_that_cannot_be_stored(self) -> None:
        server = self.machine.create()
        with self.assertRaises(server_settings.SettingsError):
            self.rename(server, "\ud800")
        self.assertEqual(server_settings.read(server.settings_path), server.settings)

    @unittest.skipUnless(os.environ.get("MW3SERVER"), "needs MW3SERVER")
    def test_real_server_takes_all_choices(self) -> None:
        program = Path(os.environ["MW3SERVER"])
        path = self.folder / "real.toml"
        everything = {
            "maps": {"rotation": sorted(catalogue.MAP_IDS)},
            "mechs": {"stock_variants": sorted(catalogue.VARIANTS)},
        }
        for given in ({}, everything):
            settings = server_settings.merge(given)
            text = server_settings.to_toml(settings, "127.0.0.1", "game")
            server_settings.write(path, text, program)
        for mech in catalogue.MECHS:
            # Accepted at its own weight, refused below: so the tons are right.
            settings = server_settings.merge({"mechs": {"stock_variants": mech["variants"]}})
            settings["mechs"]["max_tons"] = mech["tons"]
            text = server_settings.to_toml(settings, "127.0.0.1", "game")
            server_settings.write(path, text, program)
            if mech["tons"] > 30:
                settings["mechs"]["max_tons"] = mech["tons"] - 5
                text = server_settings.to_toml(settings, "127.0.0.1", "game")
                with self.assertRaises(server_settings.SettingsError):
                    server_settings.write(path, text, program)


class StatusTest(unittest.TestCase):
    def read(self, *lines: str) -> Status:
        status = Status()
        for line in lines:
            status.read_line(line, 100.0)
        return status

    def test_round(self) -> None:
        lines = ["Listening 1.2.3.4:5 0/8", "Next Map c1mp1", "Players 2/8"]
        lines += ["Player 7 Anna Lee", "Player 9 Bob", "Players Listed 2", "Lobby Timer 60"]
        status = self.read(*lines)
        self.assertEqual(status.players, {7: "Anna Lee", 9: "Bob"})
        self.assertEqual((status.phase, status.timer_ends_at), ("lobby", 160.0))
        lines += ["World Loading 1 7 9", "Next Map c1mp2"]
        status = self.read(*lines)
        self.assertEqual((status.phase, status.map_id), ("loading", "c1mp1"))
        self.assertIsNone(status.timer_ends_at)
        lines += ["Round Active 1", "Pilot Away 1 9", "Players 1/8", "Player 7 Anna Lee"]
        status = self.read(*lines, "Players Listed 1")
        self.assertEqual((status.phase, status.away), ("round", {9}))
        status = self.read(
            *lines, "Round Result 1 winner 7 7 5 0 9 1 2", "World Ended 1 kill_limit"
        )
        self.assertEqual(status.phase, "lobby")
        self.assertEqual(status.away, set())
        self.assertEqual(status.last_result["winner"], "Anna Lee")
        self.assertEqual(status.last_result["map"], "c1mp1")
        bob = {"name": "Bob", "kills": 1, "suicides": 2}
        self.assertEqual(status.last_result["scores"][1], bob)

    def test_draw_and_strangers(self) -> None:
        status = self.read("Round Result 3 draw 7 1 0 9 2 0")
        self.assertEqual(status.last_result["winner"], "")
        self.assertEqual(status.last_result["scores"][0]["name"], "Pilot 9")

    def test_asks_for_the_players_once_at_a_time(self) -> None:
        status = Status()
        for line, questions in (
            ("Listening 1.2.3.4:5 0/8", ["maps", "players"]),
            ("Players 1/8", []),
            ("Players 2/8", []),
            ("Players Listed 0", ["players"]),
            ("Players Listed 2", []),
            ("Players 1/8", ["players"]),
            ("Players Listed 1", []),
        ):
            self.assertEqual(status.read_line(line, 0.0), questions, line)

    def test_timer_stops(self) -> None:
        self.assertIsNone(self.read("Lobby Timer 60", "Lobby Timer Stopped").timer_ends_at)


class GameServerTest(MachineTestCase):
    def test_runs_and_takes_commands(self) -> None:
        server = self.start_server("Arena")
        wait_until(lambda: server.describe()["state"] == "running")
        server.send("join 7 Anna Lee")
        player = {"id": 7, "name": "Anna Lee", "away": False}
        wait_until(lambda: server.describe()["players"] == [player])
        server.send("map c1mp2")
        wait_until(lambda: server.describe()["next_map"] == "c1mp2")
        server.send("kick 8")
        wait_until(lambda: server.describe()["refusal_count"] == 1)
        server.send("kick 7")
        wait_until(lambda: server.describe()["players"] == [])
        for line in ("", "Players", "Lobby Timer x", "Round Result 1 winner 2 3", "Player 7"):
            server.send(f"print {line}")
        server.send("map c1mp1")
        wait_until(lambda: server.describe()["next_map"] == "c1mp1")
        log = server.log_after(0)
        texts = [line["text"] for line in log["lines"]]
        self.assertIn("Pilot Dropped 7 operator", texts)
        self.assertNotIn("Players Listed 0", texts)
        self.assertEqual(server.log_after(log["count"])["lines"], [])
        server.stop()
        self.assertEqual(server.describe()["state"], "stopped")
        with self.assertRaises(GameServerError):
            server.send("load")

    def test_new_settings_count_from_the_next_start(self) -> None:
        server = self.start_server("Old")
        wait_until(lambda: server.describe()["state"] == "running")
        self.rename(server, "New")
        self.assertEqual(server.describe()["name"], "Old")
        self.assertTrue(server.describe()["has_new_settings"])
        server.restart()
        wait_until(lambda: server.describe()["state"] == "running")
        self.assertEqual(server.describe()["name"], "New")
        self.assertFalse(server.describe()["has_new_settings"])

    def test_starts_again_after_a_crash(self) -> None:
        with mock.patch.object(game_server, "FIRST_RETRY_S", 0.1):
            server = self.start_server("crash")
            wait_until(lambda: "Failed to bind" in server.describe()["problem"])
            self.assertEqual(server.describe()["state"], "failed")
            self.rename(server, "fine")
            wait_until(lambda: server.describe()["state"] == "running")
            self.assertEqual(server.describe()["problem"], "")

    def test_stop_during_the_wait_after_a_crash(self) -> None:
        server = self.start_server("crash")
        wait_until(lambda: server.describe()["state"] == "failed")
        began_at = time.monotonic()
        server.stop()
        self.assertLess(time.monotonic() - began_at, 2)

    @unittest.skipIf(os.name == "nt", "the stand-in's .cmd file would be killed, not the stand-in")
    def test_ends_one_that_does_not_stop(self) -> None:
        with mock.patch.object(game_server, "STOP_TIMEOUT_S", 0.5):
            server = self.start_server("stuck")
            wait_until(lambda: server.describe()["state"] == "running")
            server.stop()
        self.assertEqual(server.describe()["state"], "stopped")

    @unittest.skipIf(os.name == "nt", "the stand-in's .cmd file would be killed, not the stand-in")
    def test_one_that_reads_nothing_holds_up_nobody(self) -> None:
        with mock.patch.object(game_server, "STOP_TIMEOUT_S", 0.5):
            server = self.start_server("deaf")
            wait_until(lambda: server.describe()["state"] == "running")
            with self.assertRaisesRegex(GameServerError, "does not answer"):
                for _ in range(100_000):
                    server.send("players")
            self.assertEqual(server.describe()["state"], "running")
            server.stop()
        self.assertEqual(server.describe()["state"], "stopped")

    def test_start_and_stop_at_the_same_time(self) -> None:
        server = self.start_server()
        changes = [server.restart, server.stop, server.start] * 4
        threads = [threading.Thread(target=change) for change in changes]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join(60)
            self.assertFalse(thread.is_alive())
        server.stop()
        self.assertIsNone(server._process)


class MachineTest(MachineTestCase):
    def test_several_servers(self) -> None:
        first, second = self.start_server("One"), self.start_server("Two")
        for server in (first, second):
            wait_until(lambda server=server: server.describe()["state"] == "running")
        ports = [server.describe()["port"] for server in self.machine.servers()]
        self.assertEqual(ports, [27930, 27940])
        first.stop()
        self.assertEqual(second.describe()["state"], "running")
        self.machine.create()
        with self.assertRaisesRegex(GameServerError, "All ports"):
            self.machine.create()

    def test_ports(self) -> None:
        first, second = self.machine.create(), self.machine.create()
        for port in (first.settings["server"]["port"], 27999):
            settings = server_settings.merge(second.settings)
            settings["server"]["port"] = port
            with self.subTest(port=port), self.assertRaises(server_settings.SettingsError):
                self.machine.change_settings(second.id, settings)

    def test_port_is_taken_until_the_next_start(self) -> None:
        server = self.start_server()
        wait_until(lambda: server.describe()["state"] == "running")
        settings = server_settings.merge(server.settings)
        settings["server"]["port"] = 27941
        self.machine.change_settings(server.id, settings)
        self.assertEqual(self.machine.create().settings["server"]["port"], 27940)
        with self.assertRaisesRegex(GameServerError, "All ports"):
            self.machine.create()

    def test_two_people_change_settings(self) -> None:
        server = self.machine.create()
        before = server.settings
        self.rename(server, "First")
        with self.assertRaisesRegex(GameServerError, "Somebody else"):
            self.machine.change_settings(server.id, before, before)
        self.machine.change_settings(server.id, before, server.settings)

    def test_same_servers_after_a_restart_of_the_machine(self) -> None:
        running, stopped = self.start_server("One"), self.start_server("Two")
        stopped.stop()
        self.machine.stop_all()
        self.assertEqual(running.describe()["state"], "stopped")
        self.machine = Machine(self.config)
        self.machine.start_wanted()
        again = self.machine.server(running.id)
        wait_until(lambda: again.describe()["state"] == "running")
        self.assertEqual(self.machine.server(stopped.id).describe()["state"], "stopped")

    def test_remove_keeps_the_settings(self) -> None:
        server = self.start_server()
        with self.assertRaisesRegex(GameServerError, "Stop the server first"):
            self.machine.remove(server.id)
        server.stop()
        self.machine.remove(server.id)
        self.assertEqual(self.machine.servers(), [])
        kept = list((self.config.data_dir / "removed").glob("*/server.toml"))
        self.assertEqual(len(kept), 1)
        with self.assertRaises(GameServerError):
            server.start()

    def test_broken_settings_leave_the_others_alone(self) -> None:
        good, bad = self.machine.create(), self.machine.create()
        for content in ("[server", "server = 5", "rules = 1", "maps = []"):
            bad.settings_path.write_text(content, encoding="utf-8")
            self.machine = Machine(self.config)
            self.assertEqual([server.id for server in self.machine.servers()], [good.id])

    def test_wrong_machine_file(self) -> None:
        for changes in (
            {"allowed_network": "0.0.0.0/0"},
            {"address": "localhost"},
            {"game_ports": []},
            {"game_ports": [1, 1]},
            {"game_ports": ["27930"]},
            {"surprise": 1},
            {"port": 0},
            {"server_list_url": "http://corecritical.dev/api/servers"},
            {"server_list_url": "https://"},
            {"server_list_url": "https://corecritical.dev:x/"},
        ):
            with self.subTest(changes=changes), self.assertRaises(ConfigError):
                self.write_config(**changes)


class PasswordTest(MachineTestCase):
    def test_password_file(self) -> None:
        path = self.folder / "password.json"
        password_file = passwords.PasswordFile(path)
        self.assertFalse(password_file.matches(""))
        with self.assertRaises(ValueError):
            password_file.set("short")
        password_file.set(PASSWORD)
        self.assertNotIn(PASSWORD, path.read_text())
        self.assertTrue(password_file.matches(PASSWORD))
        for wrong in ("", PASSWORD + " ", "\ud800" * 10, "x" * 100_000):
            self.assertFalse(password_file.matches(wrong))
        if os.name != "nt":
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)


class WebTest(MachineTestCase):
    def setUp(self) -> None:
        super().setUp()
        self.password_file = passwords.PasswordFile(self.folder / "password.json")
        self.password_file.set(PASSWORD)
        not_running_list = ServerList(self.machine, "http://127.0.0.1:1/")
        self.page = web.ControlServer(self.machine, self.password_file, not_running_list)
        thread = threading.Thread(target=self.page.serve_forever, args=(0.05,))
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.page.server_close)
        self.addCleanup(self.page.shutdown)
        self.host = f"127.0.0.1:{self.config.port}"
        self.cookie = ""

    def ask(self, method: str, path: str, body: object = None, **headers) -> tuple[int, dict]:
        connection = http.client.HTTPConnection("127.0.0.1", self.config.port, timeout=10)
        sent = {"Host": self.host, "Cookie": self.cookie}
        if method == "POST":
            sent["X-MW3-Control"] = "1"
        sent |= {name.replace("_", "-"): value for name, value in headers.items()}
        data = None if body is None and method == "GET" else json.dumps(body or {})
        connection.request(method, path, data, sent)
        response = connection.getresponse()
        content = response.read()
        self.headers = response.headers
        connection.close()
        is_json = response.headers["Content-Type"] == "application/json"
        return response.status, json.loads(content) if is_json else {}

    def sign_in(self) -> None:
        status, _ = self.ask("POST", "/api/sign-in", {"password": PASSWORD})
        self.assertEqual(status, 200)
        self.cookie = self.headers["Set-Cookie"].split(";")[0]

    def test_everything_needs_a_sign_in(self) -> None:
        server = self.machine.create()
        base = f"/api/servers/{server.id}"
        for path in ("/api/servers", f"{base}/log", f"{base}/settings", "/api/other"):
            self.assertEqual(self.ask("GET", path)[0], 401, path)
        for path in ("/api/servers", f"{base}/action", f"{base}/settings", "/api/sign-out"):
            self.assertEqual(self.ask("POST", path, {"action": "start"})[0], 401, path)
        self.assertEqual(server.describe()["state"], "stopped")
        status, start = self.ask("GET", "/api/start")
        self.assertEqual(status, 200)
        self.assertEqual(set(start), {"title", "is_signed_in", "has_password", "shortest_password"})

    def test_sign_in_and_out(self) -> None:
        self.sign_in()
        self.assertIn("HttpOnly; SameSite=Strict", self.headers["Set-Cookie"])
        self.assertEqual(self.ask("GET", "/api/servers"), (200, {"servers": []}))
        self.assertEqual(self.ask("POST", "/api/sign-out")[0], 200)
        self.assertEqual(self.ask("GET", "/api/servers")[0], 401)

    def test_new_password_ends_sign_ins(self) -> None:
        self.sign_in()
        self.password_file.set(PASSWORD + "2")
        self.assertEqual(self.ask("GET", "/api/servers")[0], 401)

    def test_wrong_tries(self) -> None:
        for _ in range(passwords.MOST_WRONG_TRIES - 1):
            self.assertEqual(self.ask("POST", "/api/sign-in", {"password": "no"})[0], 403)
        self.assertEqual(self.ask("POST", "/api/sign-in", {"password": "no"})[0], 429)
        self.assertEqual(self.ask("POST", "/api/sign-in", {"password": PASSWORD})[0], 429)
        later = time.monotonic() + passwords.WRONG_TRIES_COUNT_FOR_S + 1
        with mock.patch.object(passwords.time, "monotonic", return_value=later):
            self.sign_in()

    def test_requests_from_elsewhere(self) -> None:
        self.sign_in()
        self.assertEqual(self.ask("GET", "/", Host="evil.example")[0], 421)
        self.assertEqual(self.ask("GET", "/", Host=f"TESTBOX:{self.config.port}")[0], 200)
        for headers in (
            {"Origin": "http://evil.example"},
            {"Origin": "null"},
            {"X_MW3_Control": "0"},
        ):
            self.assertEqual(self.ask("POST", "/api/servers", **headers)[0], 403, headers)
        self.assertEqual(self.machine.servers(), [])
        origin = f"http://{self.host}"
        self.assertEqual(self.ask("POST", "/api/servers", Origin=origin)[0], 200)

    def test_other_networks_get_no_answer(self) -> None:
        for address, is_allowed in (("127.0.0.9", True), ("10.10.10.5", False), ("8.8.8.8", False)):
            self.assertEqual(self.page.verify_request(None, (address, 1)), is_allowed)

    def test_no_request_inside_another(self) -> None:
        def sent(first_lines: str) -> bytes:
            inner_body = json.dumps({"password": "wrong"})
            inner = f"POST /api/sign-in HTTP/1.1\r\nHost: {self.host}\r\nX-MW3-Control: 1\r\n"
            inner += f"Content-Length: {len(inner_body)}\r\n\r\n{inner_body}"
            request = f"{first_lines}\r\nContent-Length: {len(inner)}\r\n\r\n{inner}"
            with socket.create_connection(("127.0.0.1", self.config.port), 10) as connection:
                connection.sendall(request.encode())
                answer = b""
                with contextlib.suppress(ConnectionError):
                    while part := connection.recv(65536):
                        answer += part
                return answer

        for first_lines in (
            "POST / HTTP/1.1\r\nHost: evil.example",
            f"GET /api/start HTTP/1.1\r\nHost: {self.host}",
            f"POST / HTTP/1.1\r\nHost: {self.host}\r\nTransfer-Encoding: chunked",
        ):
            self.assertEqual(sent(first_lines).count(b"HTTP/1.1 "), 1, first_lines)
        self.assertFalse(self.page.sign_ins._wrong_tries)

    def test_several_requests_on_one_connection(self) -> None:
        connection = http.client.HTTPConnection("127.0.0.1", self.config.port, timeout=10)
        self.addCleanup(connection.close)
        for _ in range(3):
            headers = {"X-MW3-Control": "1"}
            connection.request("POST", "/api/sign-in", '{"password": "no"}', headers)
            response = connection.getresponse()
            response.read()
            self.assertEqual(response.status, 403)
            self.assertFalse(response.will_close)

    def test_cookies_of_other_programs(self) -> None:
        self.sign_in()
        own = self.cookie
        for others in ('prefs={"a":1}; %s', "x[y]=1; %s", "flag; %s", "%s; a b=c", "\xe9=1;%s"):
            self.cookie = others % own
            self.assertEqual(self.ask("GET", "/api/servers")[0], 200, others)
        self.cookie = "not_" + own
        self.assertEqual(self.ask("GET", "/api/servers")[0], 401)

    def test_one_computer_cannot_take_all_connections(self) -> None:
        address = ("127.0.0.1", self.config.port)
        idle = [socket.create_connection(address, 10) for _ in range(web.MOST_CONNECTIONS)]
        with socket.create_connection(address, 10, ("127.0.0.2", 0)) as other:
            other.sendall(f"GET /api/start HTTP/1.1\r\nHost: {self.host}\r\n\r\n".encode())
            self.assertTrue(other.recv(100).startswith(b"HTTP/1.1 200"))
        for connection in idle:
            connection.close()
        wait_until(lambda: not self.page._connections)

    def test_bad_requests(self) -> None:
        self.sign_in()
        self.assertEqual(self.ask("POST", "/api/servers", Content_Length="99999999")[0], 413)
        self.assertEqual(self.ask("POST", "/api/servers", Content_Length="-1")[0], 413)
        self.assertEqual(self.ask("POST", "/api/servers", [1])[0], 400)
        for path in ("/../machine.toml", "/app.js/..", "//etc/passwd", "/api/servers/../x/log"):
            self.assertEqual(self.ask("GET", path)[0], 404, path)

    def test_page_files(self) -> None:
        for path in ("/", "/app.js", "/settings.js", "/tools.js", "/style.css"):
            self.assertEqual(self.ask("GET", path)[0], 200, path)
        self.assertIn("default-src 'none'", self.headers["Content-Security-Policy"])

    def test_control_of_a_server(self) -> None:
        self.sign_in()
        status, answer = self.ask("POST", "/api/servers")
        self.assertEqual(status, 200)
        base = f"/api/servers/{answer['id']}"
        act = lambda action, value=None: self.ask(
            "POST", f"{base}/action", {"action": action, "value": value}
        )
        settings = self.ask("GET", f"{base}/settings")[1]["settings"]
        settings["server"]["name"] = "Ünïcode"
        self.assertEqual(self.ask("POST", f"{base}/settings", {"settings": settings})[0], 200)
        self.assertEqual(act("start"), (200, {}))
        describe = lambda: self.ask("GET", "/api/servers")[1]["servers"][0]
        wait_until(lambda: describe()["state"] == "running")
        self.assertEqual(describe()["name"], "Ünïcode")
        self.assertFalse(describe()["is_public"])
        self.assertEqual(act("set_public", True)[0], 200)
        self.assertTrue(describe()["is_public"])
        self.assertEqual(describe()["public_list"], {"is_listed": False, "problem": ""})
        self.assertEqual(act("set_public", "yes")[0], 400)
        self.assertEqual(act("next_map", "c2mp1")[0], 200)
        wait_until(lambda: describe()["next_map"] == "c2mp1")
        for action, value in (
            ("next_map", "c1mp1\nkick 7"),
            ("next_map", ["c1mp1"]),
            ("kick", "7\nload"),
            ("kick", None),
            ("explode", None),
            (None, None),
        ):
            self.assertEqual(act(action, value)[0], 400, (action, value))
        self.assertEqual(act("remove")[0], 409)
        self.assertEqual(act("stop")[0], 200)
        self.assertEqual(act("kick", 7)[0], 409)
        self.assertEqual(act("remove")[0], 200)
        self.assertEqual(act("start")[0], 409)


class FakeList(http.server.ThreadingHTTPServer):
    """Stands in for the public list on the website. It remembers what it was told."""

    def __init__(self) -> None:
        super().__init__(("127.0.0.1", 0), _FakeListHandler)
        self.url = f"http://127.0.0.1:{self.server_port}/api/servers"
        self.reports: list[dict] = []
        self.answer = (200, {"report_again_seconds": 60})


class _FakeListHandler(http.server.BaseHTTPRequestHandler):
    server: FakeList

    def log_message(self, format: str, *args) -> None:
        pass

    def do_POST(self) -> None:
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.reports.append(json.loads(body))
        status, answer = self.server.answer
        self.send_response(status)
        self.end_headers()
        self.wfile.write(json.dumps(answer).encode())


def free_game_ports(count: int) -> list[int]:
    probes = [socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(count)]
    for probe in probes:
        probe.bind(("127.0.0.1", 0))
    ports = [probe.getsockname()[1] for probe in probes]
    for probe in probes:
        probe.close()
    return ports


class ServerListTest(MachineTestCase):
    def setUp(self) -> None:
        super().setUp()
        self.config = self.write_config(game_ports=free_game_ports(3))
        self.machine = Machine(self.config)
        self.addCleanup(lambda: self.machine.stop_all())
        self.list = FakeList()
        thread = threading.Thread(target=self.list.serve_forever, args=(0.05,))
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(self.list.server_close)
        self.addCleanup(self.list.shutdown)
        for name, value in {
            "LOOK_EVERY_S": 0.02,
            "LEAST_BETWEEN_REPORTS_S": 0.1,
            "_QUESTION_TIMEOUT_S": 0.3,
        }.items():
            patch = mock.patch.object(server_list, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.reporter = ServerList(self.machine, self.list.url)

    def start_reporting(self) -> None:
        self.reporter.start()
        self.addCleanup(self.reporter.stop)

    def start_public_server(self, name: str) -> GameServer:
        server = self.start_server(name)
        server.set_public(True)
        wait_until(lambda: server.describe()["state"] == "running")
        return server

    def test_reports_only_public_servers(self) -> None:
        public = self.start_public_server("Ünïcode")
        hidden = self.start_server("Hidden")
        wait_until(lambda: hidden.describe()["state"] == "running")
        public.send("join 7 Anna")
        wait_until(lambda: public.describe()["player_count"] == 1)
        self.start_reporting()
        wait_until(lambda: self.reporter.describe(public.id)["is_listed"])
        report = self.list.reports[0]
        self.assertRegex(report["secret"], "^[0-9a-f]{64}$")
        expected = {
            "key": public.id,
            "name": "Ünïcode",
            "port": public.settings["server"]["port"],
            "local_address": None,
            "protocol": 2,
            "game_version": 40,
            "players": 1,
            "max_players": 8,
            "map": "Beachhead",
            "state": "lobby",
        }
        self.assertEqual(report["servers"], [expected])
        self.assertEqual(report["format"], 1)
        self.assertNotIn("Anna", json.dumps(report))
        hidden_state = {"is_listed": False, "problem": ""}
        self.assertEqual(self.reporter.describe(hidden.id), hidden_state)
        # Nothing has changed, so the next report is due in a minute.
        time.sleep(0.4)
        self.assertEqual(len(self.list.reports), 1)

    def test_tells_of_changes_and_of_the_end(self) -> None:
        server = self.start_public_server("Test")
        self.start_reporting()
        wait_until(lambda: self.reporter.describe(server.id)["is_listed"])
        server.send("map c2mp1")
        wait_until(lambda: len(self.list.reports) == 2)
        self.assertEqual(self.list.reports[1]["servers"][0]["map"], "Lake Bed")
        server.set_public(False)
        wait_until(lambda: len(self.list.reports) == 3)
        self.assertEqual(self.list.reports[2]["servers"], [])
        server.set_public(True)
        wait_until(lambda: len(self.list.reports) == 4)
        wait_until(lambda: self.reporter.describe(server.id)["is_listed"])
        self.reporter.stop()
        self.assertEqual(self.list.reports[4]["servers"], [])
        self.assertFalse(self.reporter.describe(server.id)["is_listed"])
        self.assertEqual(len({report["secret"] for report in self.list.reports}), 1)

    def test_nothing_is_sent_if_nothing_is_public(self) -> None:
        server = self.start_server()
        wait_until(lambda: server.describe()["state"] == "running")
        self.start_reporting()
        time.sleep(0.4)
        self.reporter.stop()
        self.assertEqual(self.list.reports, [])
        self.assertFalse((self.config.data_dir / "server-list-secret").exists())

    def test_says_what_is_wrong(self) -> None:
        server = self.start_public_server("Test")
        self.list.answer = (403, {"error": "blocked"})
        self.start_reporting()
        describe = lambda: self.reporter.describe(server.id)
        wait_until(lambda: "address" in describe()["problem"])
        self.assertFalse(describe()["is_listed"])
        self.list.answer = (429, {"error": "too_soon"})
        server.send("map c2mp1")
        wait_until(lambda: len(self.list.reports) >= 4)  # It tries again without waiting long.
        self.list.answer = (200, {})
        wait_until(lambda: describe() == {"is_listed": True, "problem": ""})

    def test_list_out_of_reach(self) -> None:
        server = self.start_public_server("Test")
        reporter = ServerList(self.machine, "http://127.0.0.1:1/")
        reporter.start()
        wait_until(lambda: "reached" in reporter.describe(server.id)["problem"])
        reporter.stop()

    def test_slow_list_holds_up_nothing(self) -> None:
        """It sends a byte at a time, and would go on like that for a long time."""
        listener = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(listener.close)

        def trickle() -> None:
            with contextlib.suppress(OSError):
                connection, _ = listener.accept()
                with connection:
                    while True:
                        connection.send(b"H")
                        time.sleep(0.05)

        threading.Thread(target=trickle, daemon=True).start()
        url = f"http://127.0.0.1:{listener.getsockname()[1]}/"
        reporter = ServerList(self.machine, url)
        began_at = time.monotonic()
        self.assertEqual(reporter._send([], 0.4), "unreachable")
        self.assertLess(time.monotonic() - began_at, 2)

    def test_late_connection_sends_nothing(self) -> None:
        connect = http.client.HTTPConnection.connect

        def connect_late(connection) -> None:
            time.sleep(0.4)
            connect(connection)

        with mock.patch.object(http.client.HTTPConnection, "connect", connect_late):
            self.assertEqual(self.reporter._send([], 0.1), "unreachable")
            time.sleep(0.6)
        self.assertEqual(self.list.reports, [])

    def test_strange_answers_of_the_list(self) -> None:
        for answer in (b"", b"[" * 4000, b"[]", b'{"error": ""}', b"\xff"):
            self.assertEqual(server_list._reason_in(answer, 500), "error 500")

    def test_stopping_never_fails(self) -> None:
        server = self.start_public_server("Test")
        self.start_reporting()
        wait_until(lambda: self.reporter.describe(server.id)["is_listed"])
        with mock.patch.object(self.reporter, "_send", side_effect=RecursionError):
            self.reporter.stop()

    def test_switched_off_while_it_is_asked(self) -> None:
        server = self.start_public_server("Test")
        ask = server_list.ask_game_server

        def ask_slowly(*arguments) -> dict | None:
            answer = ask(*arguments)
            server.set_public(False)
            return answer

        with mock.patch.object(server_list, "ask_game_server", ask_slowly):
            self.reporter._look()
        self.assertEqual(self.list.reports, [])
        self.assertEqual(self.reporter.describe(server.id)["problem"], "")

    def test_one_silent_server_does_not_blame_the_other(self) -> None:
        good = self.start_public_server("Good")
        silent = self.start_public_server("Silent")
        ask = server_list.ask_game_server
        silent_port = silent.settings["server"]["port"]

        def ask_one(address, port, stop_wanted) -> dict | None:
            return None if port == silent_port else ask(address, port, stop_wanted)

        with mock.patch.object(server_list, "ask_game_server", ask_one):
            self.reporter._look()
        self.assertEqual(self.reporter.describe(good.id), {"is_listed": True, "problem": ""})
        self.assertIn("does not answer", self.reporter.describe(silent.id)["problem"])
        # It is asked again soon, and not only with the next regular report.
        time.sleep(0.1)
        self.reporter._look()
        self.assertEqual(len(self.list.reports[1]["servers"]), 2)
        self.assertEqual(self.reporter.describe(silent.id), {"is_listed": True, "problem": ""})

    def test_secret_stays_and_is_private(self) -> None:
        path = self.folder / "secret"
        first = server_list._read_or_make_secret(path)
        self.assertEqual(server_list._read_or_make_secret(path), first)
        if os.name != "nt":
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        for broken in (b"broken", b"\xff" * 64, b"x" * 64):
            path.write_bytes(broken)
            self.assertRegex(server_list._read_or_make_secret(path), "^[0-9a-f]{64}$")

    def test_strange_answers_of_a_game_server(self) -> None:
        for answer in (b"", b"MW3R!", b"other", b"MW3R!" + b"\xff" * 30):
            with self.assertRaises((ValueError, struct.error)):
                server_list._read_answer(answer)


if __name__ == "__main__":
    unittest.main()
