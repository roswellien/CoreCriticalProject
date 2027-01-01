#!/usr/bin/env python3
"""Real dedicated rounds: one mw3server and two or more mw3 clients on this computer.

Run by hand, not by CTest: it needs the player's own game files, a GPU and a
build with MW3_DEDICATED_WORLD_DEV=ON. The clients are hidden and are driven
through their real menus by mw3's scripting options.

    python tests/run_dedicated_clients.py BUILD_DIR GAME_DIR WORK_DIR [--runs ABCDEGHIJKLMNOPQR]
        [--default-client MW3_EXE]   (run F: a build without the option)

A two rounds              B a client dies while loading   C a client dies while active
D the server restarts     E a player-hosted match         F a default client in the lobby
G one connection is cut   H both connections are cut
I a killed client is started again                        J the server crashes
K the two shoot at each other
L two matches to a kill limit, against a scripted pilot  M a match of five minutes, with several lives
N three rounds that the start timer begins, without an operator
O a round that both pilots start early with READY
P both choose a mech in the MechLab; the timer then takes one of them out of it
Q four players; one of them leaves the running round, and another one joins it
R eight players, as many as a server takes
"""

from __future__ import annotations

import argparse
import contextlib
import math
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
from typing import NamedTuple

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
HUNT_S = 120.0  # until the hunting pilot has destroyed the other mech
ARENA_S = 10  # from the loaded map to the first look at the arena
LARGEST_CORRECTION_M = 2.0  # the first seconds of a walk over open ground
COAST_S = 10  # a mech without its pilot's controls slows down over several seconds
FRAMES_LIMIT = 12000  # about 400 seconds: a client never outlives a broken run for long

# Where the menus' buttons are, in their 640x480 screen.
MULTIPLAYER, ACCEPT, NET_NAME = "132,285", "470,320", "110,56"
FIRST_GAME, JOIN = "100,143", "240,406"
READY = "514,446"
MECHLAB, LAB_CHASSIS, LAB_ACCEPT = "329,440", "470,{}", "595,460"
THROTTLE_UP = "0xc8"  # the arrow key, by its DirectInput number
TURN_LEFT, TURN_RIGHT, FIRE = "0xcb", "0xcd", "0x39"
WHOLE_MECH = 19 * 255  # its sections' armour and structure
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


class Place(NamedTuple):
    """A line that each client writes every half second: where the mechs are."""

    own: tuple[float, float]
    other: tuple[float, float] | None  # None while the client shows no other mech


def places_in(log: str) -> list[Place]:
    number = r"(-?[\d.]+)"
    own = rf"soak menus clock .* me \d+ {number} {number} {number} "
    other = rf"(?:.*; sees \d+ {number} {number} {number} )?"
    return [
        Place(
            (float(match[1]), float(match[3])),
            (float(match[4]), float(match[6])) if match[4] else None,
        )
        for match in re.finditer(own + other, log)
    ]


def pilots_in(line: str) -> dict[int, tuple[float, float]]:
    """Where the client shows each pilot's mech, its own one among them."""
    number = r"(-?[\d.]+)"
    mechs = re.findall(rf"(?:me|; sees) (\d+) {number} {number} {number} ", line)
    return {int(pilot): (float(x), float(z)) for pilot, x, _, z in mechs}


def last_pilots(client: Client) -> dict[int, tuple[float, float]]:
    lines = re.findall(r"soak menus clock .*", client.whole_log())
    assert lines, f"{client.name} is not in the arena"
    return pilots_in(lines[-1])


def expect_same_mechs(clients: list[Client], timeout_s: float = 10.0) -> None:
    """Every client shows the mechs of exactly these clients, at the same places."""
    deadline = time.monotonic() + timeout_s
    while True:
        shown = [last_pilots(client) for client in clients]
        have_all = all(len(mechs) == len(clients) for mechs in shown)
        if have_all or time.monotonic() > deadline:
            break
        time.sleep(0.2)
    for client, mechs in zip(clients, shown):
        assert mechs.keys() == shown[0].keys(), f"{client.name} shows the mechs of {list(mechs)}"
        assert len(mechs) == len(clients), f"{client.name} shows {len(mechs)} mechs"
        for pilot, place in mechs.items():
            off = math.dist(place, shown[0][pilot])
            # The lines are up to half a second apart, and a mech walks 23 m a second.
            assert off < 20.0, f"{client.name} shows the mech of {pilot} {off:.0f} m off"


def last_place(client: Client) -> Place:
    places = places_in(client.whole_log())
    assert places, f"{client.name} is not in the arena"
    return places[-1]


def wait_for_arena(client: Client) -> None:
    """The arena opens a second or two after the client has said that it has loaded."""
    deadline = time.monotonic() + ARENA_S
    while not places_in(client.whole_log().rpartition("answered loaded")[2]):
        assert time.monotonic() < deadline, f"{client.name} is not in the arena"
        time.sleep(0.1)


def expect_walking(clients: list[Client], seconds: float = 3.0) -> None:
    """The mechs of all these clients walk."""
    for client in clients:
        wait_for_arena(client)
    time.sleep(1.0)  # past the first second, in which nobody walks
    before = {client.name: last_place(client).own for client in clients}
    time.sleep(seconds)
    for client in clients:
        walked = math.dist(last_place(client).own, before[client.name])
        assert walked > 1.0, f"{client.name} walked only {walked:.1f} m"


def expect_seeing_each_other(one: Client, two: Client) -> None:
    """Each client shows the other's mech where it is."""
    for client, other in ((one, two), (two, one)):
        seen = last_place(client).other
        assert seen, f"{client.name} shows no other mech"
        off = math.dist(seen, last_place(other).own)
        # The lines are up to half a second apart, and a mech walks 23 m a second.
        assert off < 20.0, f"{client.name} shows {other.name} {off:.0f} m off"


class Setup:
    def __init__(self, build: Path, game: Path, work: Path, client: Path | None = None) -> None:
        self.build, self.game, self.work, self.port = build, game, work, free_port()
        self.client_binary = client or build / f"mw3{EXE}"
        work.mkdir(parents=True, exist_ok=True)

    def server(self, *rules: str, players: int = 2) -> Program:
        binary = self.build / f"mw3server{EXE}"
        args = world_args(self.port, self.game)
        args[args.index("--max-players") + 1] = str(players)
        return Program("server", binary, [*args, *rules], self.work)

    def server_with_timer(self, timer_s: int = 8) -> Program:
        settings = self.work / "server.toml"
        settings.write_text(
            f'[server]\naddress = "127.0.0.1"\nport = {self.port}\nmax_players = 2\n'
            f"[start]\ntimer_seconds = {timer_s}\n",
            encoding="utf-8",
        )
        args = ["--config", str(settings), "--world-check", str(self.game)]
        return Program("server", self.build / f"mw3server{EXE}", args, self.work)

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
        self, name: str, *extra: str, binary: Path | None = None, port: int | None = None,
        walks: bool = True,
    ) -> Client:  # fmt: skip
        # From a second into each round until the round is over.
        walk = ["--tap-ingame", f"{THROTTLE_UP}@30:{FRAMES_LIMIT}"] if walks else []
        return self.client(
            name, "--net-port", "0", "--net-lan", f"127.0.0.1:{port or self.port}",
            "--click-sessions", f"{FIRST_GAME}@10/1", "--click-sessions", f"{JOIN}@40/1",
            *walk, *extra, binary=binary)  # fmt: skip


def begin_load(server: Program) -> int:
    server.send("load")
    return expect_load(server)


def expect_load(server: Program) -> int:
    return int(server.expect(r"^World Loading (\d+)", 20).group(1))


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


def expect_small_corrections(client: Client) -> None:
    """On a good connection, nothing puts the client's own mech somewhere else."""
    rounds = re.findall(r"answers, .*largest ([\d.]+) m, (\d+) jumps", client.whole_log())
    assert rounds, f"{client.name} compared nothing with the server"
    for largest, jumps in rounds:
        is_small = float(largest) < LARGEST_CORRECTION_M and jumps == "0"
        assert is_small, f"{client.name}'s mech was {largest} m off, with {jumps} jumps"


def play_round(server: Program, clients: list[Client], by_timer: bool = False) -> str:
    generation = expect_load(server) if by_timer else begin_load(server)
    times = finish_load(server, clients, generation)
    expect_walking(clients)
    expect_seeing_each_other(*clients)
    unload(server, clients, generation)
    for client in clients:
        expect_small_corrections(client)
    return f"round {generation}: " + ", ".join(times)


def run_two_rounds(setup: Setup) -> str:
    with (setup.server() as server, setup.joining_client("test") as one,
          setup.joining_client("best") as two):  # fmt: skip
        server.expect(r"^Players 2/2$", JOIN_S)
        return "; ".join(play_round(server, [one, two]) for _ in range(2))


def run_round_by_ready(setup: Setup) -> str:
    timer_s = 60
    # A second after both are in the lobby.
    press = ("--click-players", f"{READY}@30/2")
    with (
        setup.server_with_timer(timer_s) as server,
        setup.joining_client("test", *press) as one,
        setup.joining_client("best", *press) as two,
    ):
        server.expect(rf"^Lobby Timer {timer_s}$", JOIN_S)
        began = time.monotonic()
        server.expect(r"^Lobby Timer [1-5]$", 15)
        played = play_round(server, [one, two], by_timer=True)
        assert time.monotonic() - began < timer_s, "READY did not shorten the timer"
        # Each round takes READY back, so the next one has the whole time again.
        server.expect(rf"^Lobby Timer {timer_s}$", 15)
        return played


def choose_in_lab(row_y: int, lab_again: bool) -> list[str]:
    """Clicks counted from the frame in which both players are in the lobby."""
    args = ["--verbose", "--click-players", f"{MECHLAB}@30/2",
            "--click-players", f"{LAB_CHASSIS.format(row_y)}@150/2",
            "--click-players", f"{LAB_ACCEPT}@210/2"]  # fmt: skip
    if lab_again:
        args += ["--click-players", f"{MECHLAB}@300/2"]
    return args


def run_mechs_from_the_lab(setup: Setup) -> str:
    timer_s = 25
    with (
        setup.server_with_timer(timer_s) as server,
        setup.joining_client("test", *choose_in_lab(93, lab_again=False)) as one,
        setup.joining_client("best", *choose_in_lab(145, lab_again=True)) as two,
    ):
        server.expect(rf"^Lobby Timer {timer_s}$", JOIN_S)
        chosen = [
            client.expect(r"lobby back from the lab, mech (\d+)", timer_s).group(1)
            for client in (one, two)
        ]
        assert chosen[0] != chosen[1], f"both have mech {chosen[0]}"
        # The second one is in the lab again when the round begins, and changes nothing there.
        two.expect(r"state Lab State", timer_s)
        played = play_round(server, [one, two], by_timer=True)
        last = re.findall(r"lobby back from the lab, mech (\d+)", two.whole_log())
        assert last == [chosen[1]] * 2, f"the lab closed with mechs {last}"
        return f"mechs {chosen[0]} and {chosen[1]}; {played}"


def run_rounds_by_timer(setup: Setup) -> str:
    with (setup.server_with_timer() as server, setup.joining_client("test") as one,
          setup.joining_client("best") as two):  # fmt: skip
        server.expect(r"^Players 2/2$", JOIN_S)
        return "; ".join(play_round(server, [one, two], by_timer=True) for _ in range(3))


def turn_and_fire(turn: str, last_frame: int = 1400) -> list[str]:
    """Turn towards the other mech, which starts beside this one, and fire for 40 s."""
    keys = ["--tap-ingame", f"{turn}@90:156"]
    for first_frame in range(200, last_frame, 40):
        keys += ["--tap-ingame", f"{FIRE}@{first_frame}:{first_frame + 15}"]
    return keys


def damage_shown(client: Client) -> list[tuple[str, int]]:
    """What the client showed of each pilot's mech as the round ended, by their places."""
    lines = re.findall(r"left of the mechs((?: \d+:\d+)+)", client.whole_log())
    assert lines, f"{client.name} said nothing of the damage"
    pairs = [mech.split(":") for mech in lines[-1].split()]
    return [(pilot, int(left)) for pilot, left in pairs]


def run_fight(setup: Setup) -> str:
    with setup.server() as server, setup.joining_client("test", *turn_and_fire(TURN_RIGHT)) as one:
        # The first one to join gets the first place, which decides who turns where.
        server.expect(r"^Players 1/2$", JOIN_S)
        with setup.joining_client("best", *turn_and_fire(TURN_LEFT)) as two:
            server.expect(r"^Players 2/2$", JOIN_S)
            generation = begin_load(server)
            finish_load(server, [one, two], generation)
            time.sleep(1400 / 30 + 5)  # until the last shot has landed
            unload(server, [one, two], generation)
            in_one, in_two = damage_shown(one), damage_shown(two)
    assert in_one == in_two, f"the first client shows {in_one} left, the second {in_two}"
    left = [mech[1] for mech in in_one]
    assert len(left) == 2, f"{len(left)} mechs at the end"
    assert min(left) < WHOLE_MECH, "nobody was hit"
    return f"left of the mechs {left[0]} and {left[1]}, of {WHOLE_MECH}"


def expect_result(server: Program, clients: list[Client], generation: int, reason: str,
                  timeout_s: float) -> str:  # fmt: skip
    """The round ends by itself, and both clients have counted what the server has."""
    server.expect(rf"^Round Result {generation} (.*)$", timeout_s)
    server.expect(rf"^World Ended {generation} {reason}$")
    expect_back_in_lobby(clients, generation)
    outcome, *score = re.findall(
        rf"^Round Result {generation} (draw|winner \d+) (.*)$", "\n".join(server.log), re.M
    )[-1]
    for client in clients:
        shown = re.findall(r"dedicated round: score (.*)", client.whole_log())
        assert shown and shown[-1].strip() == score[0], (
            f"{client.name} shows the score {shown[-1:]}, the server has {score[0]}"
        )
    return f"{outcome}, score {score[0]}"


def lives_shown(client: Client) -> int:
    return client.whole_log().count("this pilot's mech has come back")


def run_matches_to_kill_limit(setup: Setup) -> str:
    results = []
    # Scripted keys cannot aim well enough to destroy a mech. The other pilot is the tests'
    # own, which hunts the client's mech. That stands still, in the open.
    hunter_binary = setup.build / f"server_world_peer{EXE}"
    hunter_args = [str(setup.port), "Hunter"]
    with (setup.server("--kill-limit", "1") as server, setup.joining_client("test", walks=False) as client,
          Program("hunter", hunter_binary, hunter_args, setup.work) as hunter):  # fmt: skip
        server.expect(r"^Players 2/2$", JOIN_S)
        hunter_id = hunter.expect(r"^Joined (\d+)$").group(1)
        for _ in range(2):
            generation = begin_load(server)
            hunter.expect(rf"^Round Load {generation} ")
            hunter.send("loaded")
            finish_load(server, [client], generation)
            hunter.expect(rf"^Round Active {generation}$")
            hunter.send("hunt")
            result = expect_result(server, [client], generation, "kill_limit", HUNT_S)
            assert result.startswith(f"winner {hunter_id},"), result
            results.append(result)
            server.expect(r"^World Idle$", 15)
    return "; ".join(results)


def walk_out_of_the_arena() -> list[str]:
    """The mech is destroyed at the edge after about 100 s, and its successor walks on."""
    return ["--tap-ingame", f"{TURN_LEFT}@90:156"]  # to the west, where nothing is in the way


def run_match_on_time(setup: Setup) -> str:
    with (setup.server("--time-limit", "5", "--kill-limit", "unlimited") as server,
          setup.joining_client("test", *walk_out_of_the_arena()) as one):  # fmt: skip
        server.expect(r"^Players 1/2$", JOIN_S)
        with setup.joining_client("best") as two:
            server.expect(r"^Players 2/2$", JOIN_S)
            generation = begin_load(server)
            finish_load(server, [one, two], generation)
            result = expect_result(server, [one, two], generation, "time_limit", 5 * 60 + 30)
            in_one, in_two = damage_shown(one), damage_shown(two)
    lives = lives_shown(one)
    assert lives > 0, "no mech has come back"
    assert in_one == in_two, "the clients show different damage"
    return f"{result}; the first mech came back {lives} times"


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
        expect_walking([staying])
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
    first, last = 1400, 1580  # late enough for a slow start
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
            clicks_end = started + (last + 60) * FRAME_MS / 1000 + 15  # loads delay the frames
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
        expect_walking([one, two])
        expect_seeing_each_other(one, two)

        set_cut(True)
        for client in lost:
            client.expect(rf"round {generation}: connection lost, staying", DEAD_CLIENT_S)
            server.expect(rf"^Pilot Away {generation} \d+$", DEAD_CLIENT_S)
        time.sleep(COAST_S)  # by now each lost mech has stopped, here and on the server
        stood_at = {client.name: last_place(client).own for client in lost}
        if not cut_both:
            # The one who stayed still hears from the server where the mech stopped.
            at_server = last_place(one).other
            assert at_server, "the lost pilot's mech is gone"
            off = math.dist(at_server, stood_at[two.name])
            assert off < 10.0, f"the lost mech stopped {off:.0f} m from the server's"
        time.sleep(2.0)
        for client in lost:
            slid = math.dist(last_place(client).own, stood_at[client.name])
            assert slid < 0.5, f"{client.name} still moves without a connection"
        set_cut(False)
        back_at = time.monotonic()
        for client in lost:
            client.expect(rf"round {generation}: back after a lost connection", RETURN_S)
            client.expect(rf"round {generation}: answered loaded$")
            server.expect(rf"^Pilot Returned {generation} \d+$")
        back_after = time.monotonic() - back_at
        for client in lost:
            # A walker covers at most 23 m a second, from where its mech stood.
            returned_to = math.dist(last_place(client).own, stood_at[client.name])
            assert returned_to < 40.0, f"{client.name} came back {returned_to:.0f} m away"
        # The pilot who stayed has long reached the wall at the end of this way.
        expect_walking(lost)
        expect_seeing_each_other(one, two)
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
            expect_walking([staying, killed], seconds=6.0)
            expect_seeing_each_other(staying, killed)
            killed.kill()
            left_at = last_place(killed).own
            start = places_in(killed.whole_log())[0].own
            assert math.dist(left_at, start) > 60.0, "too near its start to tell the two apart"
        with setup.joining_client("best") as restarted:
            restarted.expect(rf"round {generation}: answered loaded$", JOIN_S + ROUND_S)
            server.expect(rf"^Pilot Returned {generation} \d+$")
            restarted.expect(r"soak menus clock ", ROUND_S)
            # The server's mech walked on for half a second and then took some 30 m to
            # stop, and the last place in the log can be half a second old.
            off = math.dist(places_in(restarted.whole_log())[0].own, left_at)
            assert off < 60.0, f"the restarted client's mech is {off:.0f} m from its old place"
            expect_walking([restarted])  # the other one may stand at a wall by now
            expect_seeing_each_other(staying, restarted)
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


def run_pilots_come_and_go(setup: Setup) -> str:
    # The game leaves the server properly when it has drawn its last frame.
    leaves = ["--frames", "2400"]
    with (setup.server(players=4) as server, setup.joining_client("test") as one,
          setup.joining_client("best") as two, setup.joining_client("set") as three):  # fmt: skip
        staying = [one, two, three]
        with setup.joining_client("bet", *leaves) as leaving:
            server.expect(r"^Players 4/4$", JOIN_S)
            generation = begin_load(server)
            finish_load(server, [*staying, leaving], generation)
            for client in (*staying, leaving):
                wait_for_arena(client)
            expect_same_mechs([*staying, leaving])
            leaving.wait_exit(120)
        server.expect(r"^Players 3/4$", 10)
        expect_same_mechs(staying, timeout_s=30.0)
        with setup.joining_client("tee") as newcomer:
            newcomer.expect(rf"round {generation}: answered loaded$", JOIN_S + ROUND_S)
            wait_for_arena(newcomer)
            everybody = [*staying, newcomer]
            expect_same_mechs(everybody)
            expect_walking([newcomer])
            unload(server, everybody, generation)
            shown = [damage_shown(client) for client in everybody]
            assert all(mechs == shown[0] for mechs in shown), f"different damage: {shown}"
    return "one left and one came, and everybody showed the same mechs"


def run_full_server(setup: Setup) -> str:
    names = ("test", "best", "set", "bet", "tee", "bee", "see", "beset")
    with setup.server(players=len(names)) as server, contextlib.ExitStack() as stack:
        clients = [stack.enter_context(setup.joining_client(name)) for name in names]
        server.expect(r"^Players 8/8$", JOIN_S)
        generation = begin_load(server)
        finish_load(server, clients, generation)
        for client in clients:
            wait_for_arena(client)
        expect_same_mechs(clients)
        expect_walking(clients)
        expect_same_mechs(clients)
        unload(server, clients, generation)
        shown = [damage_shown(client) for client in clients]
        assert all(mechs == shown[0] for mechs in shown), f"different damage: {shown}"
    return f"all {len(names)} showed the same mechs"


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
    parser.add_argument("--runs", default="ABCDEGHIJKLMNOPQR")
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
        "K": run_fight,
        "L": run_matches_to_kill_limit,
        "M": run_match_on_time,
        "N": run_rounds_by_timer,
        "O": run_round_by_ready,
        "P": run_mechs_from_the_lab,
        "Q": run_pilots_come_and_go,
        "R": run_full_server,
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
