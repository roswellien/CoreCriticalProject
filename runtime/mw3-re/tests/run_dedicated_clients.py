#!/usr/bin/env python3
"""Real dedicated rounds: one mw3server and two mw3 clients on this computer.

Run by hand, not by CTest: it needs the player's own game files, a GPU and a
build with MW3_DEDICATED_WORLD_DEV=ON. The clients are hidden and are driven
through their real menus by mw3's scripting options.

    python tests/run_dedicated_clients.py BUILD_DIR GAME_DIR WORK_DIR [--runs ABCDEGHIJ]
        [--default-client MW3_EXE]   (run F: a build without the option)

A two rounds              B a client dies while loading   C a client dies while active
D the server restarts     E a player-hosted match         F a default client in the lobby
G one connection is cut   H both connections are cut
I a killed client is started again                        J the server crashes
"""

from __future__ import annotations

import argparse
import os
import re
import select
import socket
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_server_world import (
    ManagedProcess,
    find_world_child,
    free_port,
    wait_pid_exit,
    world_args,
)

EXE = ".exe" if os.name == "nt" else ""
FRAME_MS = 33
JOIN_S = 60.0
ROUND_S = 70.0  # the server's own load limit is 60
# Both ends give the other up after 15 silent seconds, also during a load.
DEAD_CLIENT_S = 20.0
SHORT_CUT_S = 7.0  # nobody may notice this one
# One attempt of five seconds may just have begun; then two seconds of pause.
RETURN_S = 15.0
FRAMES_LIMIT = 12000  # about 400 seconds: a client never outlives a broken run for long

# Where the menus' buttons are, in their 640x480 screen.
MULTIPLAYER, ACCEPT, NET_NAME = "132,285", "470,320", "110,56"
FIRST_GAME, JOIN = "100,143", "240,406"
LETTER_KEYS = {"b": "0x30", "e": "0x12", "s": "0x1f", "t": "0x14"}


class Program(ManagedProcess):
    """A process whose whole output is kept, for searching and for the report."""

    def __init__(self, name: str, binary: Path, args: list[str], work: Path, env=None) -> None:
        super().__init__(binary, args, work, env)
        self.name, self.log = name, []

    def read_line(self, timeout_s: float = 10.0) -> str:
        line = super().read_line(timeout_s)
        self.log.append(line)
        return line

    def expect(self, pattern: str, timeout_s: float = 10.0) -> re.Match[str]:
        """The next line holding `pattern`; earlier lines are passed over."""
        deadline = time.monotonic() + timeout_s
        while (left := deadline - time.monotonic()) > 0:
            try:
                line = self.read_line(left)
            except AssertionError:
                break
            if match := re.search(pattern, line):
                return match
        tail = "\n    ".join(self.log[-12:])
        raise AssertionError(f"{self.name}: no {pattern!r} in {timeout_s:.0f} s; last:\n    {tail}")


class Client(Program):
    """The game. It writes to mw3.log in its own folder, not to its output."""

    def __init__(self, name: str, binary: Path, args: list[str], work: Path) -> None:
        env = os.environ | {"MW3_BOX_ANSWER": "1"}
        super().__init__(name, binary, args, work, env)
        self.log_file = work / name / "mw3.log"
        self.log_file.unlink(missing_ok=True)  # an earlier run's
        self.log_at = 0

    def read_line(self, timeout_s: float = 10.0) -> str:
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            if self.log_file.exists():
                with self.log_file.open("rb") as file:
                    file.seek(self.log_at)
                    raw = file.readline()
                if raw.endswith(b"\n"):  # not a line still being written
                    self.log_at += len(raw)
                    line = raw.decode("utf-8", "replace").rstrip()
                    self.log.append(line)
                    return line
            time.sleep(0.02)
        raise AssertionError(f"{self.name}: no more lines")

    def whole_log(self) -> str:
        return self.log_file.read_text("utf-8", "replace")

    def kill(self) -> None:
        """Dies at once, telling nobody, as a crash would."""
        assert self.proc
        self.proc.kill()
        self.proc.wait(timeout=30)  # a busy graphics driver can hold it up


SEARCH_ANSWER = b"MW3R!"


class Cable:
    """The network between one client and the server, which a run can cut."""

    def __init__(self, server_port: int) -> None:
        self.server = ("127.0.0.1", server_port)
        self.client_side, self.server_side = self._open_socket(), self._open_socket()
        self.port = self.client_side.getsockname()[1]
        self.is_cut = False
        self.is_closing = False
        self.thread = threading.Thread(target=self._carry, daemon=True)

    @staticmethod
    def _open_socket() -> socket.socket:
        end = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        end.bind(("127.0.0.1", 0))
        return end

    def __enter__(self) -> Cable:
        self.thread.start()
        return self

    def __exit__(self, *_: object) -> None:
        self.is_closing = True
        self.thread.join()
        self.client_side.close()
        self.server_side.close()

    def _carry(self) -> None:
        client = None
        while not self.is_closing:
            readable, _, _ = select.select([self.client_side, self.server_side], [], [], 0.1)
            for end in readable:
                try:
                    data, sender = end.recvfrom(65536)
                except ConnectionResetError:  # Windows: nobody was there for the last one
                    continue
                is_from_client = end is self.client_side
                if is_from_client:
                    client = sender
                if self.is_cut:
                    continue
                if is_from_client:
                    self.server_side.sendto(data, self.server)
                elif client is not None:
                    self.client_side.sendto(self._with_own_port(data), client)

    def _with_own_port(self, data: bytes) -> bytes:
        """A search answer names the server's port; the client must use this one."""
        server_port = self.server[1].to_bytes(2, "little")
        own_port = self.port.to_bytes(2, "little")
        if not data.startswith(SEARCH_ANSWER):
            return data
        port_at = len(SEARCH_ANSWER) + 4  # after the protocol number
        assert data[port_at : port_at + 2] == server_port, "the search answer has changed"
        return data[:port_at] + own_port + data[port_at + 2 :]


def type_name(name: str, first_frame: int) -> list[str]:
    args = []
    for index, letter in enumerate(name):
        args += ["--tap", f"{LETTER_KEYS[letter]}@{first_frame + 4 * index}"]
    return args


class Setup:
    def __init__(self, build: Path, game: Path, work: Path, client: Path | None = None) -> None:
        self.build, self.game, self.work, self.port = build, game, work, free_port()
        self.client_binary = client or build / f"mw3{EXE}"
        work.mkdir(parents=True, exist_ok=True)

    def server(self) -> Program:
        binary = self.build / f"mw3server{EXE}"
        return Program("server", binary, world_args(self.port, self.game), self.work)

    def client(self, name: str, *extra: str, binary: Path | None = None) -> Client:
        """A client that names its pilot and opens the connection screen."""
        write_dir = self.work / name
        write_dir.mkdir(exist_ok=True)
        args = ["--install", str(self.game), "--write-dir", str(write_dir), "--no-launcher",
                "--hidden", "--nosound", "--net-bind", "127.0.0.1", "--net-soak",
                "--frame-ms", str(FRAME_MS), "--frames", str(FRAMES_LIMIT),
                "--click-at", f"{MULTIPLAYER}@40"]  # fmt: skip
        # The name is typed twice: for a new pilot, and in the connection screen
        # for a game folder that already has one, which both clients would take
        # over. Two players with one name cannot join the same game.
        args += type_name(name, 70) + type_name(name, 145)
        args += ["--click-at", f"{ACCEPT}@100", "--click-at", f"{NET_NAME}@135", *extra]
        return Client(name, binary or self.client_binary, args, self.work)

    def joining_client(
        self, name: str, *extra: str, binary: Path | None = None, port: int | None = None
    ) -> Client:
        return self.client(
            name, "--net-port", "0", "--net-lan", f"127.0.0.1:{port or self.port}",
            "--click-sessions", f"{FIRST_GAME}@10/1", "--click-sessions", f"{JOIN}@40/1",
            *extra, binary=binary)  # fmt: skip


def begin_load(server: Program) -> int:
    server.send("load")
    return int(server.expect(r"^World Loading (\d+)").group(1))


def finish_load(server: Program, clients: list[Client], generation: int) -> list[str]:
    times = []
    for client in clients:
        load = client.expect(rf"round {generation}: load returned after ([\d.]+) s", ROUND_S)
        client.expect(rf"round {generation}: answered loaded$")
        times.append(f"{client.name} {load.group(1)} s")
    server.expect(rf"^Round Active {generation}$", ROUND_S)
    return times


def expect_back_in_lobby(clients: list[Client], generation: int) -> None:
    for client in clients:
        client.expect(rf"round {generation}: returning to the lobby", ROUND_S)
        client.expect(r"multiplayer page 2")


def unload(server: Program, clients: list[Client], generation: int) -> None:
    server.send("unload")
    server.expect(r"^World Idle$", 15)
    expect_back_in_lobby(clients, generation)


def play_round(server: Program, clients: list[Client]) -> str:
    generation = begin_load(server)
    times = finish_load(server, clients, generation)
    time.sleep(1.0)  # held in the arena for a while
    unload(server, clients, generation)
    return f"round {generation}: " + ", ".join(times)


def expect_no_mech(clients: list[Client]) -> None:
    for client in clients:
        assert not any("soak menus game in" in line for line in client.log), client.name


def run_two_rounds(setup: Setup) -> str:
    with (setup.server() as server, setup.joining_client("test") as one,
          setup.joining_client("best") as two):  # fmt: skip
        server.expect(r"^Players 2/2$", JOIN_S)
        rounds = [play_round(server, [one, two]) for _ in range(2)]
        expect_no_mech([one, two])
        return "; ".join(rounds)


def run_client_dies(setup: Setup, while_loading: bool) -> str:
    with setup.server() as server, setup.joining_client("test") as staying:
        with setup.joining_client("best") as dying:
            server.expect(r"^Players 2/2$", JOIN_S)
            assert server.proc
            generation = begin_load(server)
            if while_loading:
                dying.expect(rf"round {generation}: loading map")
            else:
                finish_load(server, [staying, dying], generation)
            dying.kill()
            died_at = time.monotonic()
            # Slow to look up, so after the kill: the load must not finish first.
            world = find_world_child(server.proc.pid)
            died_loading = "load returned" not in dying.whole_log()
            assert died_loading == while_loading, "the client died at the wrong moment"
        server.expect(rf"^Pilot Away {generation} \d+$", DEAD_CLIENT_S)
        noticed_after = time.monotonic() - died_at
        assert noticed_after < DEAD_CLIENT_S, f"noticed only after {noticed_after:.0f} s"

        # The round goes on for the one who is left, in the same world.
        if while_loading:
            staying.expect(rf"round {generation}: answered loaded$", ROUND_S)
            if f"Round Active {generation}" not in server.log:
                server.expect(rf"^Round Active {generation}$", 5)
        time.sleep(3.0)
        assert "returning to the lobby" not in staying.whole_log(), "the round ended"
        assert find_world_child(server.proc.pid) == world
        unload(server, [staying], generation)
        assert wait_pid_exit(world), "mw3world is still running"

        # With the round over, the dead client's place is free for anybody.
        with setup.joining_client("set") as newcomer:
            server.expect(r"^Players 2/2$", JOIN_S)
            again = play_round(server, [staying, newcomer])
        return f"noticed after {noticed_after:.0f} s, round went on; then {again}"


def run_server_restarts(setup: Setup) -> str:
    # The connection screen lists the server again after the loss; a scripted
    # click only knows the first time, so these come at fixed frames. The name
    # is the pilot's own again by then, so it is typed again too.
    first, last = 1000, 1180
    clicks = ["--click-at", f"{NET_NAME}@{first - 50}"]
    for frame in range(first, last, 90):
        clicks += ["--click-at", f"{FIRST_GAME}@{frame}", "--click-at", f"{JOIN}@{frame + 30}"]
    started = time.monotonic()
    first_client = setup.joining_client("test", *clicks, *type_name("test", first - 40))
    second_client = setup.joining_client("best", *clicks, *type_name("best", first - 40))
    with first_client as one, second_client as two:
        clients = [one, two]
        with setup.server() as server:
            server.expect(r"^Players 2/2$", JOIN_S)
            generation = begin_load(server)
            finish_load(server, clients, generation)
            server.close_stdin()
            server.wait_exit(15)
        for client in clients:
            client.expect(r"box answered 1 .*Connection to the dedicated server was lost", 40)
        lost_after = time.monotonic() - started
        assert lost_after < (first - 50) * FRAME_MS / 1000, "the names were typed too early"
        with setup.server() as server:
            server.expect(r"^Players 2/2$", JOIN_S + last * FRAME_MS / 1000)
            clicks_end = started + (last + 60) * FRAME_MS / 1000 + 5
            time.sleep(max(0.0, clicks_end - time.monotonic()))
            again = play_round(server, clients)
        assert again.startswith("round 1:"), again  # a new server counts from 1
        return f"told of the loss; then {again}"


def expect_same_arena(client: Client) -> None:
    log = client.whole_log()
    assert log.count("loading map") == 1, f"{client.name} loaded the map again"
    assert "returning to the lobby" not in log, f"{client.name} left the arena"


def run_connection_cut(setup: Setup, cut_both: bool) -> str:
    with (setup.server() as server, Cable(setup.port) as cable_one, Cable(setup.port) as cable_two,
          setup.joining_client("test", port=cable_one.port) as one,
          setup.joining_client("best", port=cable_two.port) as two):  # fmt: skip
        server.expect(r"^Players 2/2$", JOIN_S)
        assert server.proc
        generation = begin_load(server)
        finish_load(server, [one, two], generation)
        world = find_world_child(server.proc.pid)
        cables = [cable_one, cable_two] if cut_both else [cable_two]
        lost = [one, two] if cut_both else [two]

        def set_cut(is_cut: bool) -> None:
            for cable in cables:
                cable.is_cut = is_cut

        set_cut(True)
        time.sleep(SHORT_CUT_S)
        set_cut(False)
        time.sleep(2.0)
        for client in (one, two):
            assert "connection lost" not in client.whole_log(), "a short cut was noticed"

        set_cut(True)
        for client in lost:
            client.expect(rf"round {generation}: connection lost, staying", DEAD_CLIENT_S)
            server.expect(rf"^Pilot Away {generation} \d+$", DEAD_CLIENT_S)
        time.sleep(3.0)
        set_cut(False)
        back_at = time.monotonic()
        for client in lost:
            client.expect(rf"round {generation}: back after a lost connection", RETURN_S)
            client.expect(rf"round {generation}: answered loaded$")
            server.expect(rf"^Pilot Returned {generation} \d+$")
        back_after = time.monotonic() - back_at
        time.sleep(2.0)
        for client in (one, two):
            expect_same_arena(client)
        assert find_world_child(server.proc.pid) == world, "the world was replaced"
        unload(server, [one, two], generation)
        assert wait_pid_exit(world), "mw3world is still running"
        return f"back {back_after:.0f} s after the network, in the same round and world"


def run_killed_client_returns(setup: Setup) -> str:
    with setup.server() as server, setup.joining_client("test") as staying:
        with setup.joining_client("best") as killed:
            server.expect(r"^Players 2/2$", JOIN_S)
            assert server.proc
            generation = begin_load(server)
            finish_load(server, [staying, killed], generation)
            world = find_world_child(server.proc.pid)
            killed.kill()
        with setup.joining_client("best") as restarted:
            restarted.expect(rf"round {generation}: answered loaded$", JOIN_S + ROUND_S)
            server.expect(rf"^Pilot Returned {generation} \d+$")
            time.sleep(2.0)
            expect_same_arena(staying)
            expect_same_arena(restarted)
            assert find_world_child(server.proc.pid) == world, "the world was replaced"
            unload(server, [staying, restarted], generation)
            key_file = setup.work / "best" / "dedicated-return-key.txt"
            assert not key_file.exists(), "the key outlived the round"
    return "the restarted client is in its old place"


def run_server_crashes(setup: Setup) -> str:
    with setup.joining_client("test") as one, setup.joining_client("best") as two:
        clients = [one, two]
        with setup.server() as server:
            server.expect(r"^Players 2/2$", JOIN_S)
            generation = begin_load(server)
            finish_load(server, clients, generation)
            assert server.proc
            server.proc.kill()
            server.proc.wait(timeout=30)
        for client in clients:
            client.expect(rf"round {generation}: connection lost, staying", DEAD_CLIENT_S)
        with setup.server() as server:
            for client in clients:
                client.expect(rf"round {generation}: over when the connection came", RETURN_S)
                client.expect(r"multiplayer page 2")
            server.expect(r"^Players 2/2$", RETURN_S)
            again = play_round(server, clients)
    return f"both went to the new server's lobby by themselves; then {again}"


def run_player_hosted(setup: Setup) -> str:
    search_port = free_port()
    host_clicks = ["--click-at", "421,406@180"]
    for point in ("183,430@60/2", "246,290@100/2", "515,446@140/2", "585,418@600/2"):
        host_clicks += ["--click-players", point]  # LOCK OPTIONS, its OK, READY, START
    host = setup.client("test", "--net-port", str(setup.port), "--net-discovery",
                        str(search_port), *host_clicks)  # fmt: skip
    guest = setup.client(
        "best", "--net-port", "0", "--net-lan", f"127.0.0.1:{search_port}",
        "--click-sessions", f"{FIRST_GAME}@10/1", "--click-sessions", f"{JOIN}@40/1",
        "--click-players", "515,446@300/2")  # fmt: skip
    with host, guest:
        for client in (host, guest):
            client.expect(r"soak menus game in", 90)
            client.expect(r"soak menus clock .* me \d+ .*; sees ", 20)
            assert not any("dedicated round" in line for line in client.log)
    return "both launched and see each other"


def run_default_client(setup: Setup) -> str:
    default_client = setup.client_binary
    with (setup.server() as server, setup.joining_client("test", binary=default_client) as one,
          setup.joining_client("best", binary=setup.build / f"mw3{EXE}") as two):  # fmt: skip
        server.expect(r"^Players 2/2$", JOIN_S)
        server.send("load")
        server.expect(r"^World Rejected client_unsupported$")
        server.assert_quiet(3.0)
        for client in (one, two):
            assert client.proc and client.proc.poll() is None
    return "refused, both still in the lobby"


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawTextHelpFormatter
    )
    parser.add_argument("build", type=Path)
    parser.add_argument("game", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--runs", default="ABCDEGHIJ")
    parser.add_argument("--default-client", type=Path)
    options = parser.parse_args()
    if "F" in options.runs and not options.default_client:
        parser.error("run F needs --default-client")

    scenarios = {
        "A": run_two_rounds,
        "B": lambda setup: run_client_dies(setup, while_loading=True),
        "C": lambda setup: run_client_dies(setup, while_loading=False),
        "D": run_server_restarts,
        "E": run_player_hosted,
        "F": run_default_client,
        "G": lambda setup: run_connection_cut(setup, cut_both=False),
        "H": lambda setup: run_connection_cut(setup, cut_both=True),
        "I": run_killed_client_returns,
        "J": run_server_crashes,
    }
    failed = False
    # Three at a time: each run has its own port and folders, and the load
    # times stay close to those of a single run.
    with ThreadPoolExecutor(3) as pool:
        runs = {}
        for name in options.runs:
            client = options.default_client if name == "F" else None
            setup = Setup(options.build.resolve(), options.game.resolve(),
                          options.work.resolve() / name, client)  # fmt: skip
            runs[name] = pool.submit(scenarios[name], setup)
        for name, run in runs.items():
            try:
                print(f"{name} ok: {run.result()}", flush=True)
            except (AssertionError, OSError, subprocess.SubprocessError) as error:
                failed = True
                print(f"{name} FAILED: {error}", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
