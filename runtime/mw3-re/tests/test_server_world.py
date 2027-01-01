#!/usr/bin/env python3
"""Cross-platform loopback integration tests for mw3server's rounds."""

from __future__ import annotations

import contextlib, ctypes, math, os, queue, shutil, signal, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path
from typing import NamedTuple

SHORT_S, READY_S, DEADLINE_S, MIN_DEADLINE_S, PERSIST_S = 10.0, 35.0, 75.0, 55.0, 0.35
# From its first round on, a pilot is dropped after 15 silent seconds, also while it loads.
LONG_LOAD_S, ALLOWED_SILENCE_S, SILENCE_LIMIT_S, SILENCE_MARGIN_S = 20, 8, 15, 5
SLOW_START_S = 12
# A running mech needs a few seconds to stop. The original's units are metres.
STOP_LIMIT_S, STILL_UNITS = 15.0, 0.05
# From the two starts to a kill. Only one of the two mechs may be walking.
FIGHT_S = 60.0
RESPAWN_S, LONGEST_FALL_S = 7.1, 10.0
WORLD_NAME = "mw3world.exe" if os.name == "nt" else "mw3world"
MAP_KEY = 0x100  # c1mp1
MOST_PLACES = 16  # kDedicatedPlaces
MAD_CATS = Path(__file__).with_name("mad_cats.toml")
MAD_CAT = 9  # the chassis
# DedicatedRoundEnd in znet_session.h
OPERATOR, _, _, SERVER_WORLD_FAILED, DEADLINE, SERVER_STOPPING, _, KILL_LIMIT = range(1, 9)


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def isolated_env(temp_dir: Path) -> dict[str, str]:
    temp_dir.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["TMP"] = env["TEMP"] = env["TMPDIR"] = str(temp_dir)
    return env


def run_short(binary: Path, args: list[str], cwd: Path, pipe_stdin: bool = False):
    kw: dict[str, object] = {"input": ""} if pipe_stdin else {"stdin": subprocess.DEVNULL}
    return subprocess.run(
        [str(binary), *args], cwd=str(cwd), capture_output=True, text=True,
        encoding="utf-8", errors="replace", timeout=SHORT_S, check=False, **kw,  # type: ignore
    )


def is_pid_alive(pid: int) -> bool:
    """Safely observe PID liveness without signaling or killing."""
    if pid <= 0:
        return False
    if os.name == "nt":
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
        k32.OpenProcess.restype = ctypes.c_void_p
        k32.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
        k32.CloseHandle.argtypes = [ctypes.c_void_p]
        handle = k32.OpenProcess(0x00101000, 0, pid)
        if not handle:
            return ctypes.get_last_error() == 5
        try:
            return k32.WaitForSingleObject(handle, 0) == 0x00000102
        finally:
            k32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    stat = Path(f"/proc/{pid}/stat")
    try:
        return not stat.exists() or not stat.read_text("utf-8", "replace").rsplit(")", 1)[-1].lstrip().startswith("Z")
    except OSError:
        return False


def wait_pid_exit(pid: int, timeout_s: float = SHORT_S) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline and is_pid_alive(pid):
        time.sleep(0.05)
    return not is_pid_alive(pid)


def wait_stall_pid(scratch_root: Path, exclude: set[int] | None = None) -> int:
    seen, deadline = exclude or set(), time.monotonic() + SHORT_S
    while time.monotonic() < deadline:
        for pid_file in scratch_root.glob("*/stall_child.pid"):
            try:
                raw = pid_file.read_text(encoding="ascii")
            except OSError:
                continue
            if raw.endswith("\n") and raw.strip().isdigit() and int(raw) not in seen and int(raw) > 0:
                return int(raw)
        time.sleep(0.05)
    raise AssertionError(f"Timed out waiting for stall_child.pid under {scratch_root}")


class ManagedProcess:
    """Child process with threaded stdout/stderr pumps and guaranteed cleanup."""

    def __init__(self, binary: Path, args: list[str], cwd: Path, env=None) -> None:
        self._cmd, self._cwd, self._env = [str(binary), *args], cwd, env
        self.proc: subprocess.Popen[str] | None = None
        self._q: queue.Queue[str | None] = queue.Queue()
        self.stdout_lines, self.stderr_lines, self._threads = [], [], []
        # What the server says about mechs. It may come between any two other lines.
        self._mech_lines: queue.Queue[str | None] = queue.Queue()

    def _drain(self, stream, out_q, sink: list[str]) -> None:
        try:
            for raw in stream:
                line = raw.rstrip("\r\n")
                if len(sink) < 256:
                    sink.append(line)
                if out_q is not None:
                    is_about_mech = line.startswith("Pilot Mech ")
                    (self._mech_lines if is_about_mech else out_q).put(line)
        finally:
            if out_q is not None:
                out_q.put(None)

    def __enter__(self) -> ManagedProcess:
        self.proc = subprocess.Popen(
            self._cmd, cwd=str(self._cwd), env=self._env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            encoding="utf-8", errors="replace", bufsize=1,
        )
        for stream, out_q, sink in ((self.proc.stdout, self._q, self.stdout_lines), (self.proc.stderr, None, self.stderr_lines)):
            t = threading.Thread(target=self._drain, args=(stream, out_q, sink), daemon=True)
            t.start()
            self._threads.append(t)
        return self

    def send(self, line: str) -> None:
        assert self.proc and self.proc.stdin
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def close_stdin(self) -> None:
        if self.proc and self.proc.stdin and not self.proc.stdin.closed:
            self.proc.stdin.close()

    def read_line(self, timeout_s: float = SHORT_S) -> str:
        try:
            line = self._q.get(timeout=timeout_s)
        except queue.Empty as exc:
            raise AssertionError(f"Timeout {self._cmd[0]}; err={self.stderr_lines!r}") from exc
        assert line is not None, f"EOF {self._cmd[0]}; err={self.stderr_lines!r}"
        return line

    def read_mech_line(self, timeout_s: float = SHORT_S) -> str:
        try:
            return self._mech_lines.get(timeout=timeout_s)
        except queue.Empty as exc:
            raise AssertionError(f"No mech line; out={self.stdout_lines!r}") from exc

    def assert_no_mech_line(self) -> None:
        assert self._mech_lines.empty(), self._mech_lines.get()

    def wait_prefix(self, prefix: str, timeout_s: float = SHORT_S, no_ready: bool = False) -> str:
        deadline = time.monotonic() + timeout_s
        while (rem := deadline - time.monotonic()) > 0:
            line = self.read_line(timeout_s=rem)
            assert not (no_ready and line.startswith(("World Ready ", "Round Active "))), f"Unexpected ready: {line!r}"
            if line.startswith(prefix):
                return line
        raise AssertionError(f"Timeout for {prefix!r}; out={self.stdout_lines!r}")

    def assert_quiet(self, wait_s: float) -> None:
        try:
            raise AssertionError(f"Unexpected stdout: {self._q.get(timeout=wait_s)!r}")
        except queue.Empty:
            return

    def assert_quiet_except(self, prefix: str, wait_s: float) -> None:
        deadline = time.monotonic() + wait_s
        while (rem := deadline - time.monotonic()) > 0:
            try:
                line = self._q.get(timeout=rem)
            except queue.Empty:
                return
            assert line is not None and line.startswith(prefix), f"Unexpected stdout: {line!r}"

    def wait_exit(self, timeout_s: float = SHORT_S) -> int:
        assert self.proc is not None
        rc = self.proc.wait(timeout=timeout_s)
        for t in self._threads:
            t.join(timeout=1.0)
        return rc

    def __exit__(self, exc_type, exc, tb) -> None:
        try:
            if self.proc is not None:
                try:
                    self.close_stdin()
                except OSError:
                    pass
                # A server stops by itself then, and its world with it. Of a killed one, the
                # world can still hold its folder when the test wants to delete that.
                with contextlib.suppress(subprocess.TimeoutExpired):
                    self.proc.wait(timeout=3.0)
                if self.proc.poll() is None:
                    self.proc.terminate()
                    try:
                        self.proc.wait(timeout=3.0)
                    except subprocess.TimeoutExpired:
                        self.proc.kill()
                        self.proc.wait(timeout=3.0)
                for s in (self.proc.stdout, self.proc.stderr):
                    if s is not None:
                        s.close()
        finally:
            for t in self._threads:
                t.join(timeout=1.0)


def parse_joined(line: str) -> int:
    p = line.split()
    assert len(p) == 2 and p[0] == "Joined" and p[1].isdigit() and int(p[1]) > 0
    return int(p[1])


def parse_loading(line: str, ids: set[int]) -> tuple[int, tuple[int, int]]:
    p = line.split()
    assert len(p) == 5 and p[:2] == ["World", "Loading"]
    gen, a, b = int(p[2]), int(p[3]), int(p[4])
    assert gen >= 1 and a != b and {a, b} == ids
    return gen, (a, b)


def verify_ready(line: str, gen: int, pilots: tuple[int, int]) -> None:
    p = line.split()
    assert len(p) == 11 and p[:2] == ["World", "Ready"]
    assert int(p[2]) == gen and (int(p[3]), int(p[7])) == pilots
    c0, c1 = tuple(float(v) for v in p[4:7]), tuple(float(v) for v in p[8:11])
    assert all(math.isfinite(v) for v in c0 + c1) and c0 != c1


def assert_full(peer_bin: Path, port: int, name: str, cwd: Path) -> None:
    with ManagedProcess(peer_bin, [str(port), name], cwd) as third:
        assert third.read_line() == "Full" and third.wait_exit() == 0


def world_args(port: int, root: Path) -> list[str]:
    """A server whose rounds start only with the command load, and in which all have Mad Cats."""
    return ["--config", str(MAD_CATS), *plain_world_args(port, root)]


def plain_world_args(port: int, root: Path) -> list[str]:
    return ["--bind", "127.0.0.1", "--port", str(port), "--max-players", "2", "--game-dir", str(root), "--manual-start"]


def start_round(srv: ManagedProcess, peers: dict[int, ManagedProcess], map_key: int = MAP_KEY) -> tuple[int, tuple[int, int]]:
    """Loads a round and waits until both peers have been told to load it."""
    deadline = time.monotonic() + SHORT_S
    while True:
        srv.send("load")
        line = srv.wait_prefix("World ")
        # A result sent just before may still be on its way.
        if line != "World Rejected busy" or time.monotonic() > deadline:
            break
        time.sleep(0.05)
    gen, pilots = parse_loading(line, set(peers))
    for peer in peers.values():
        assert peer.read_line() == f"Round Load {gen} {map_key} {pilots[0]} {pilots[1]}"
    return gen, pilots


def activate(srv: ManagedProcess, early: ManagedProcess, late: ManagedProcess, peers: dict[int, ManagedProcess]) -> int:
    """The round starts for both pilots at once, when the later one has loaded."""
    gen, pilots = start_round(srv, peers)
    early.send("loaded")
    verify_ready(srv.read_line(timeout_s=READY_S), gen, pilots)
    srv.assert_quiet(PERSIST_S)
    early.assert_quiet(PERSIST_S)
    late.send("loaded")
    for program in (srv, early, late):
        assert program.read_line() == f"Round Active {gen}"
    return gen


def expect_ended(peers: list[ManagedProcess], gen: int, reason: int) -> None:
    for peer in peers:
        assert peer.read_line() == f"Round Ended {gen} {reason}"


def read_return_key(peer: ManagedProcess) -> str:
    peer.send("key")
    word, key = peer.read_line().split()
    assert word == "Key" and len(key) == 32 and int(key, 16) != 0
    return key


def expect_back_in_round(peer: ManagedProcess, pilot_id: int, gen: int, pilots: tuple[int, int]) -> None:
    """The pilot has joined during the round, and has been told to load it."""
    assert parse_joined(peer.read_line()) == pilot_id
    assert peer.read_line() == f"Round Load {gen} {MAP_KEY} {pilots[0]} {pilots[1]}"


def list_world_children(server_pid: int) -> list[int]:
    """The mw3world processes that this server started; never any other."""
    if os.name == "nt":
        query = f"(Get-CimInstance Win32_Process -Filter \"ParentProcessId={server_pid} AND Name='mw3world.exe'\").ProcessId"
        out = subprocess.run(["powershell", "-NoProfile", "-Command", query], capture_output=True, text=True, timeout=30, check=True)
        return [int(word) for word in out.stdout.split()]
    else:
        pids = []
        for stat in Path("/proc").glob("[0-9]*/stat"):
            try:
                name, fields = stat.read_text("utf-8", "replace").rsplit(")", 1)
            except OSError:
                continue
            if name.endswith("(mw3world") and int(fields.split()[1]) == server_pid:
                pids.append(int(stat.parent.name))
        return pids


def find_world_child(server_pid: int) -> int:
    pids = list_world_children(server_pid)
    assert len(pids) == 1, f"Expected one mw3world under {server_pid}: {pids}"
    return pids[0]


def start_stalled(srv: ManagedProcess, peers: dict[int, ManagedProcess], scratch: Path, seen: set[int]) -> tuple[int, int]:
    """A world that never becomes ready, with both pilots already loaded."""
    gen, _ = start_round(srv, peers)
    pid = wait_stall_pid(scratch, seen)
    seen.add(pid)
    for peer in peers.values():
        peer.send("loaded")
    return gen, pid


def write_settings(path: Path, text: str) -> Path:
    path.write_text(text, encoding="utf-8")
    return path


def test_cli(normal_srv: Path, dev_srv: Path, game_root: Path, work_dir: Path) -> None:
    port = free_port()
    p, r = str(port), str(game_root)
    res = run_short(normal_srv, plain_world_args(port, game_root), work_dir, pipe_stdin=True)
    assert res.returncode != 0 and res.stderr.strip() and "Listening" not in res.stdout
    empty = work_dir / "empty_root"
    empty.mkdir(exist_ok=True)
    good = write_settings(work_dir / "good_café.toml", '[server]\nname = "Friday"\n')
    bad = write_settings(work_dir / "bad.toml", "[server]\nprot = 5\n")
    rules_only = write_settings(work_dir / "rules.toml", "[rules]\nkill_limit = 10\n")
    three = write_settings(work_dir / "three.toml", "[server]\nmax_players = 3\n[start]\nmin_players = 3\n")
    no_folder = write_settings(work_dir / "no_folder.toml", '[server]\ngame_dir = ""\n')
    checked = run_short(dev_srv, ["--check-config", str(good)], work_dir)
    assert checked.returncode == 0 and checked.stdout.split("\n")[0] == "Settings OK" and not checked.stderr
    example = Path(__file__).resolve().parents[1] / "docs" / "dedicated-server.example.toml"
    assert run_short(dev_srv, ["--check-config", str(example)], work_dir).returncode == 0
    # Whatever this server could not start with is refused here, too.
    assert run_short(normal_srv, ["--check-config", str(good)], work_dir).returncode == 0
    assert "cannot run rounds" in run_short(normal_srv, ["--check-config", str(example)], work_dir).stderr
    assert run_short(dev_srv, ["--check-config", str(three)], work_dir).returncode == 0
    assert "game_dir" in run_short(dev_srv, ["--check-config", str(no_folder)], work_dir).stderr
    no_such_mech = write_settings(work_dir / "no_mech.toml", '[mechs]\nstock_variants = ["Atlas: Primary"]\n')
    refused = run_short(dev_srv, ["--check-config", str(no_such_mech)], work_dir)
    assert refused.returncode != 0 and "line 2" in refused.stderr and "Atlas: Primary" in refused.stderr
    assert "cannot run rounds" in run_short(normal_srv, ["--check-config", str(MAD_CATS)], work_dir).stderr
    refused = run_short(dev_srv, ["--check-config", str(bad)], work_dir)
    assert refused.returncode != 0 and "line 2" in refused.stderr and "prot" in refused.stderr
    for args, pipe in (
        (["--bind", "127.0.0.1", "--port", p, "--max-players", "9", "--game-dir", r], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--game-dir", r, "--help"], True),
        (["--check-content", r, "--game-dir", r], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--game-dir", r, "--game-dir", r], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--game-dir", ""], True),
        (plain_world_args(port, empty), True),
        ([*plain_world_args(port, game_root), "--kill-limit", "2"], True),
        ([*plain_world_args(port, game_root), "--kill-limit", "0"], True),
        ([*plain_world_args(port, game_root), "--kill-limit", "100"], True),
        ([*plain_world_args(port, game_root), "--time-limit", "1"], True),
        ([*plain_world_args(port, game_root), "--time-limit"], True),
        ([*plain_world_args(port, game_root), "--time-limit", "5", "--time-limit", "10"], True),
        ([*plain_world_args(port, game_root), "--no-respawn", "--no-respawn"], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--no-respawn"], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--manual-start"], True),
        ([*plain_world_args(port, game_root), "--manual-start"], True),
        ([*plain_world_args(port, game_root), "--config", str(good)], True),
        (["--config"], True),
        (["--config", str(work_dir / "missing.toml"), *plain_world_args(port, game_root)], True),
        (["--config", str(bad), *plain_world_args(port, game_root)], True),
        (["--config", str(rules_only)], True),  # these need --game-dir
        (["--config", str(MAD_CATS)], True),
        (["--config", str(three), "--max-players", "2"], True),
        (["--check-config"], True),
        (["--check-config", str(good), "--port", p], True),
        (["--port", p, "--check-config", str(good)], True),
    ):
        out = run_short(dev_srv, args, work_dir, pipe_stdin=pipe)
        assert out.returncode != 0 and out.stderr.strip() and "Listening" not in out.stdout


def test_runs_as_a_service(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Everything in the settings file, no pipe for commands, and a signal that ends it."""
    if os.name == "nt":
        return
    port = free_port()
    settings = write_settings(
        work_dir / "service.toml",
        f'[server]\naddress = "127.0.0.2"\nport = {port}\ngame_dir = "{game_root.as_posix()}"\n'
        "[start]\nmin_players = 2\ntimer_seconds = 5\n",
    )
    log = work_dir / "service.log"
    with log.open("w") as out:
        server = subprocess.Popen([str(dev_srv), "--config", str(settings)], cwd=work_dir,
                                  stdin=subprocess.DEVNULL, stdout=out, stderr=out)
    try:
        def wait_for(line: str, timeout_s: float) -> None:
            deadline = time.monotonic() + timeout_s
            while line not in log.read_text():
                assert server.poll() is None, log.read_text()
                assert time.monotonic() < deadline, f"no {line!r} in: {log.read_text()}"
                time.sleep(0.05)

        wait_for(f"Listening 127.0.0.2:{port} 0/8", SHORT_S)
        address = f"127.0.0.2:{port}"
        with (ManagedProcess(peer_bin, [address, "Alpha"], work_dir) as p1,
              ManagedProcess(peer_bin, [address, "Bravo"], work_dir) as p2):
            wait_for("World Loading 1", 20)
            for peer in (p1, p2):
                parse_joined(peer.read_line())
                assert peer.read_line().startswith("Round Load 1 ")
                peer.send("loaded")
            wait_for("Round Active 1", READY_S)
            # A world that hangs ends its round, and the next one starts.
            os.kill(find_world_child(server.pid), signal.SIGSTOP)
            wait_for("World Failed 1 child_failed", 30)
            wait_for("World Loading 2", 20)
            world = find_world_child(server.pid)
            server.send_signal(signal.SIGTERM)
            assert server.wait(SHORT_S) == 0, log.read_text()
            assert wait_pid_exit(world), "mw3world is still running"
    finally:
        if server.poll() is None:
            server.kill()
            server.wait()


def test_real_cycles(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "real_tmp_café")
    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        for cmd, exp in (("load", "World Rejected invalid_roster"), ("bogus", "World Rejected invalid_command"), ("x" * 128, "World Rejected invalid_command")):
            srv.send(cmd)
            assert srv.read_line() == exp
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            assert srv.read_line() == "Players 1/2"
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                assert id1 != id2 and srv.read_line() == "Players 2/2"
                assert_full(peer_bin, port, "Charlie", work_dir)
                # No start timer, so no smallest number of players: READY is of no use here.
                wait_answer(p1, "lobby", lambda lobby: lobby == [0, 0, 0, id1, 0, id2, 0])
                # Reject surplus loads in one read and across the byte budget.
                for count in (8, 200):
                    srv.send("bad\n" * count + "load")
                    for _ in range(8):
                        assert srv.read_line() == "World Rejected invalid_command"
                    assert srv.read_line() == "World Rejected command_limit"
                srv.send("unload")
                assert srv.read_line() == "World Rejected no_round"
                peers, last_gen = {id1: p1, id2: p2}, 0
                for early, late in ((p1, p2), (p2, p1)):
                    gen = activate(srv, early, late, peers)
                    assert gen > last_gen
                    last_gen = gen
                    srv.send("load")
                    assert srv.read_line() == "World Rejected busy"
                    srv.send("unload")
                    assert srv.read_line() == f"World Ended {gen} operator"
                    expect_ended([p1, p2], gen, OPERATOR)
                    assert srv.read_line() == "World Idle"
                p2.send("leave")
                assert p2.wait_exit() == 0 and srv.read_line() == "Players 1/2"
            p1.send("leave")
            assert p1.wait_exit() == 0 and srv.read_line() == "Players 0/2"
        srv.send("load")
        assert srv.read_line() == "World Rejected invalid_roster"
        srv.assert_quiet(PERSIST_S)
        assert srv.proc is not None and srv.proc.poll() is None
        srv.close_stdin()
        assert srv.wait_exit() == 0 and srv.stderr_lines == []


def test_kick(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """The operator removes a pilot, in the lobby and in a round. The place is free at once."""
    port, env = free_port(), isolated_env(work_dir / "kick_tmp")
    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        srv.send("players")
        assert srv.read_line() == "Players Listed 0"
        for pilot in ("1", "0", "-1", "x", "", "99999999999", "1 2"):
            srv.send(f"kick {pilot}")
            assert srv.read_line() == "World Rejected unknown_pilot", pilot
        with ManagedProcess(peer_bin, [str(port), "Alpha One"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            assert srv.read_line() == "Players 1/2"
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                assert srv.read_line() == "Players 2/2"
                srv.send("players")
                listed = [srv.read_line() for _ in range(3)]
                assert listed == [f"Player {id1} Alpha One", f"Player {id2} Bravo", "Players Listed 2"]
                srv.send(f"kick {id2}")
                assert {srv.read_line(), srv.read_line()} == {f"Pilot Dropped {id2} operator", "Players 1/2"}
                assert p2.wait_exit() == 0
            # In a round, the others play on, and somebody else gets the place.
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                assert srv.read_line() == "Players 2/2"
                gen = activate(srv, p1, p2, {id1: p1, id2: p2})
                return_key = read_return_key(p2)
                srv.send(f"kick {id2}")
                expected = {f"Pilot Dropped {id2} operator", "Players 1/2", f"Pilot Away {gen} {id2}", f"Pilot Left {gen} {id2}"}
                assert {srv.read_line() for _ in range(4)} == expected
                assert p2.wait_exit() == 0
            with ManagedProcess(peer_bin, [str(port), "Bravo", return_key], work_dir) as p3:
                id3 = parse_joined(p3.read_line())
                assert id3 not in (id1, id2)  # the old key is worth nothing
                assert {srv.read_line(), srv.read_line()} == {"Players 2/2", f"Pilot Joined {gen} {id3}"}
                assert p3.read_line().startswith(f"Round Load {gen} ")
                # Also one whose connection is lost at the moment.
                return_key = read_return_key(p3)
                p3.proc.kill()
                lost = {f"Pilot Away {gen} {id3}", "Players 1/2"}
                assert {srv.read_line(timeout_s=30), srv.read_line()} == lost
                srv.send(f"kick {id3}")
                assert {srv.read_line(), srv.read_line()} == {f"Pilot Dropped {id3} operator", f"Pilot Left {gen} {id3}"}
                srv.send(f"kick {id3}")
                assert srv.read_line() == "World Rejected unknown_pilot"
            with ManagedProcess(peer_bin, [str(port), "Bravo", return_key], work_dir) as p4:
                id4 = parse_joined(p4.read_line())
                assert id4 not in (id1, id2, id3)
                assert {srv.read_line(), srv.read_line()} == {"Players 2/2", f"Pilot Joined {gen} {id4}"}
                srv.send("unload")
                assert srv.read_line() == f"World Ended {gen} operator" and srv.read_line() == "World Idle"
        assert srv.stderr_lines == []


def test_round_ends(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "ends_tmp")
    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2" and srv.proc is not None
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            assert srv.read_line() == "Players 1/2"

            # A released client stays in the lobby; the load is refused.
            with ManagedProcess(peer_bin, [str(port), "Old", "v1"], work_dir) as old:
                parse_joined(old.read_line())
                assert srv.read_line() == "Players 2/2"
                srv.send("load")
                assert srv.read_line() == "World Rejected client_unsupported"
                srv.assert_quiet(PERSIST_S)
                assert old.proc and old.proc.poll() is None and p1.proc and p1.proc.poll() is None
                old.send("leave")
                assert old.wait_exit() == 0 and old.stdout_lines[1:] == []
                assert srv.read_line() == "Players 1/2"

            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                peers = {id1: p1, parse_joined(p2.read_line()): p2}
                assert srv.read_line() == "Players 2/2"

                # One pilot cannot load the map. The other one gets its round.
                gen, pilots = start_round(srv, peers)
                p1.send("failed")
                assert srv.read_line() == f"Pilot Load Failed {gen} {id1}"
                p2.send("loaded")
                verify_ready(srv.read_line(timeout_s=READY_S), gen, pilots)
                assert srv.read_line() == f"Round Active {gen}" and p2.read_line() == f"Round Active {gen}"
                srv.send("unload")
                assert srv.read_line() == f"World Ended {gen} operator"
                expect_ended([p1, p2], gen, OPERATOR)
                assert srv.read_line() == "World Idle"

                # The operator gives up while both are still loading.
                gen, _ = start_round(srv, peers)
                srv.send("unload")
                assert srv.wait_prefix("World Ended ") == f"World Ended {gen} operator"
                expect_ended([p1, p2], gen, OPERATOR)
                assert srv.read_line() == "World Idle"
                srv.send("load")
                assert srv.read_line() == "World Rejected busy"  # both may still be loading
                p1.send("loaded")
                p2.send("loaded")

                # The world dies while the round is active.
                gen = activate(srv, p1, p2, peers)
                world_pid = find_world_child(srv.proc.pid)
                os.kill(world_pid, signal.SIGTERM if os.name == "nt" else signal.SIGKILL)
                assert srv.read_line() == f"World Failed {gen} child_failed"
                expect_ended([p1, p2], gen, SERVER_WORLD_FAILED)
                assert srv.read_line() == "World Idle" and wait_pid_exit(world_pid)

                # The server stops while the round is active.
                gen = activate(srv, p2, p1, peers)
                world_pid = find_world_child(srv.proc.pid)
                srv.close_stdin()
                expect_ended([p1, p2], gen, SERVER_STOPPING)
                assert srv.wait_exit() == 0 and srv.stderr_lines == [] and wait_pid_exit(world_pid)
                assert p1.wait_exit() == 0 and p2.wait_exit() == 0


def test_round_outlives_connections(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "outlives_tmp")

    def join(name: str, *key: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *key], work_dir)

    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2" and srv.proc is not None
        with join("Alpha") as p1, join("Bravo") as p2:
            id1, id2 = parse_joined(p1.read_line()), parse_joined(p2.read_line())
            srv.wait_prefix("Players 2/2")
            gen = activate(srv, p1, p2, {id1: p1, id2: p2})
            world_pid = find_world_child(srv.proc.pid)
            pilots = parse_loading(next(line for line in srv.stdout_lines if line.startswith("World Loading ")), {id1, id2})[1]
            key1, key2 = read_return_key(p1), read_return_key(p2)
            assert key1 != key2

            # A crashed game is back before the server has missed it.
            p2.send("crash")
            assert p2.wait_exit() == 3
            with join("Bravo", key2) as p2_back:
                expect_back_in_round(p2_back, id2, gen, pilots)
                for line in ("Players 1/2", "Players 2/2", f"Pilot Away {gen} {id2}", f"Pilot Returned {gen} {id2}"):
                    assert srv.read_line() == line
                p2_back.send("loaded")
                assert p2_back.read_line() == f"Round Active {gen}"
                srv.assert_quiet(PERSIST_S)

                # Now both games crash. The empty round goes on and holds both places.
                p1.send("crash")
                p2_back.send("crash")
                assert p1.wait_exit() == 3 and p2_back.wait_exit() == 3
            away = {srv.wait_prefix("Pilot Away ", timeout_s=SILENCE_LIMIT_S + SILENCE_MARGIN_S) for _ in range(2)}
            assert away == {f"Pilot Away {gen} {id1}", f"Pilot Away {gen} {id2}"}
            assert_full(peer_bin, port, "Charlie", work_dir)
            srv.send("load")
            assert srv.wait_prefix("World ") == "World Rejected busy"

        # The first pilot returns, and quits. Then its place is free for anybody.
        with join("Alpha", key1) as p1:
            expect_back_in_round(p1, id1, gen, pilots)
            assert srv.wait_prefix("Pilot ") == f"Pilot Returned {gen} {id1}"
            p1.send("loaded")
            assert p1.read_line() == f"Round Active {gen}"
            p1.send("leave")
            assert p1.wait_exit() == 0
        assert srv.wait_prefix("Pilot ") == f"Pilot Away {gen} {id1}"
        assert srv.read_line() == f"Pilot Left {gen} {id1}"
        with join("Charlie") as p3:
            id3 = parse_joined(p3.read_line())
            assert id3 not in (id1, id2)
            now = tuple(id3 if pilot == id1 else pilot for pilot in pilots)
            assert p3.read_line() == f"Round Load {gen} {MAP_KEY} {now[0]} {now[1]}"
            assert srv.wait_prefix("Pilot ") == f"Pilot Joined {gen} {id3}"
            # Known while it still loads, so that it can tell a later failure from one of the load.
            wait_answer(p3, "begun", lambda begun: begun == [1])
            p3.send("loaded")
            assert p3.read_line() == f"Round Active {gen}"

            # It has been one round in one world all along.
            assert find_world_child(srv.proc.pid) == world_pid
            srv.send("unload")
            assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
            expect_ended([p3], gen, OPERATOR)
            assert srv.read_line() == "World Idle" and wait_pid_exit(world_pid)
        assert not any(line.startswith("World Aborted ") for line in srv.stdout_lines)


class MechState:
    """One mech in the peer's answer to "state"."""

    FIELDS = 9

    def __init__(self, words: list[str]) -> None:
        self.pilot, self.controls_step = int(words[0]), int(words[1])
        self.position = tuple(float(word) for word in words[2:5])
        self.facing = (float(words[5]), float(words[6]))
        self.torso_yaw, self.is_crouched = float(words[7]), words[8] == "1"

    def distance_to(self, other: MechState) -> float:
        return math.dist(self.position, other.position)


def read_state(peer: ManagedProcess) -> tuple[int, dict[int, MechState]]:
    """The world's step, and the mechs by their pilots, as this peer last heard."""
    peer.send("state")
    words = peer.read_line().split()
    assert words[0] == "State" and len(words) % MechState.FIELDS == 2
    mechs = [MechState(words[at:at + MechState.FIELDS]) for at in range(2, len(words), MechState.FIELDS)]
    return int(words[1]), {mech.pilot: mech for mech in mechs}


def wait_until_still(viewer: ManagedProcess, pilot: int, is_steered: bool = False) -> MechState:
    """Waits until the pilot's mech rests while the world goes on, with or without its pilot."""
    deadline = time.monotonic() + STOP_LIMIT_S
    step, mechs = read_state(viewer)
    while time.monotonic() < deadline:
        time.sleep(1.0)
        later_step, later_mechs = read_state(viewer)
        assert later_step > step
        if later_mechs[pilot].distance_to(mechs[pilot]) < STILL_UNITS:
            assert (later_mechs[pilot].controls_step > 0) == is_steered
            return later_mechs[pilot]
        step, mechs = later_step, later_mechs
    raise AssertionError(f"The mech of pilot {pilot} did not stop")


def test_movement(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "movement_tmp")

    def join(name: str, *key: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *key], work_dir)

    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with join("Alpha") as p1:
            id1 = parse_joined(p1.read_line())
            with join("Bravo") as p2:
                id2 = parse_joined(p2.read_line())
                srv.wait_prefix("Players 2/2")
                gen = activate(srv, p1, p2, {id1: p1, id2: p2})
                key2 = read_return_key(p2)

                # The world keeps the game's pace, and mechs without a pilot's controls stand.
                time.sleep(1.0)
                began, (first_step, at_start) = time.monotonic(), read_state(p1)
                time.sleep(3.0)
                step, mechs = read_state(p1)
                steps_per_second = (step - first_step) / (time.monotonic() - began)
                assert 27 < steps_per_second < 33, steps_per_second
                assert all(mechs[pilot].distance_to(at_start[pilot]) < STILL_UNITS for pilot in (id1, id2))

                # Both walk. Sending ten times as many steps gives no more speed.
                p2.send("hurry 10")
                p1.send("drive 1 0")
                p2.send("drive 1 0")
                time.sleep(6.0)
                mechs = read_state(p1)[1]
                honest, hurried = (mechs[pilot].distance_to(at_start[pilot]) for pilot in (id1, id2))
                assert honest > 30 and 0.8 < hurried / honest < 1.2, (honest, hurried)
                assert mechs[id1].controls_step > 100

                # A flood of steps does not keep the other pilot's from the world.
                p2.send("hurry 1000")
                time.sleep(1.0)
                p1.send("drive 0 0")
                resting = wait_until_still(p1, id1, is_steered=True)
                p1.send("drive 1 0")
                time.sleep(4.0)
                mechs = read_state(p1)[1]
                assert mechs[id1].distance_to(resting) > 5 and mechs[id1].controls_step > 0
                p2.send("hurry 1")

                # A crashed game's mech stops, long before the server gives the connection up.
                # The other one walks on and turns.
                p2.send("crash")
                assert p2.wait_exit() == 3
                p1.send("drive 1 0.5")
                stopped = wait_until_still(p1, id2)
                turned = read_state(p1)[1][id1]
                assert turned.distance_to(mechs[id1]) > 10
                assert abs(turned.facing[1] - mechs[id1].facing[1]) > 0.05
                assert not any(line.startswith("Pilot Away ") for line in srv.stdout_lines)

            # The pilot returns to the same mech on the same spot, and counts its steps from 1 again.
            with join("Bravo", key2) as p2:
                assert parse_joined(p2.read_line()) == id2
                assert p2.read_line().startswith(f"Round Load {gen} ")
                p2.send("loaded")
                assert p2.read_line() == f"Round Active {gen}"
                time.sleep(0.5)
                assert read_state(p2)[1][id2].distance_to(stopped) < STILL_UNITS
                p2.send("drive -1 0")
                time.sleep(4.0)
                moved = read_state(p2)[1][id2]
                assert moved.distance_to(stopped) > 5 and 0 < moved.controls_step < 200

                # Silence on a good connection stops the mech too. It obeys again afterwards.
                p2.send("let go")
                resting = wait_until_still(p2, id2)
                p2.send("drive 0 0 1")
                time.sleep(2.0)
                assert read_state(p1)[1][id2].is_crouched
                p2.send("drive 1 0")
                time.sleep(4.0)
                assert read_state(p1)[1][id2].distance_to(resting) > 5
                p2.send("leave")
                assert p2.wait_exit() == 0
            # Its mech goes with it, and that is no kill.
            score = wait_for_score(p1, lambda score: set(score) == {id1}, LONGEST_FALL_S)
            assert score[id1].kills == 0

            # A newcomer gets a new one some seconds later.
            with join("Charlie") as p3:
                id3 = parse_joined(p3.read_line())
                assert p3.read_line().startswith(f"Round Load {gen} ")
                p3.send("loaded")
                assert p3.read_line() == f"Round Active {gen}"
                p3.send("drive 0 0")
                wait_for_score(p3, lambda score: id3 in score and score[id3].respawns == 1, RESPAWN_S + LONGEST_FALL_S)
                mechs = read_state(p3)[1]
                assert set(mechs) == {id1, id3}
                p3.send("drive 1 0")
                time.sleep(4.0)
                assert read_state(p1)[1][id3].distance_to(mechs[id3]) > 5
                srv.send("unload")
                assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
        assert not any(line.startswith("World Aborted ") for line in srv.stdout_lines)


class MechCombat(NamedTuple):
    """One mech in the peer's answer to "combat"."""

    shots: int
    is_shut_down: bool
    ammunition: int


def read_combat(peer: ManagedProcess) -> dict[int, MechCombat]:
    """The mechs' weapons by their pilots, as this peer last heard."""
    peer.send("combat")
    words = peer.read_line().split()
    assert words[0] == "Combat" and len(words) % 4 == 1
    numbers = [int(word) for word in words[1:]]
    mechs = [numbers[at : at + 4] for at in range(0, len(numbers), 4)]
    return {
        pilot: MechCombat(shots, shut_down == 1, ammunition)
        for pilot, shots, shut_down, ammunition in mechs
    }


def test_weapons(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "weapons_tmp")

    def join(name: str, *key: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *key], work_dir)

    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with join("Alpha") as p1:
            id1 = parse_joined(p1.read_line())
            with join("Bravo") as p2:
                id2 = parse_joined(p2.read_line())
                srv.wait_prefix("Players 2/2")
                gen = activate(srv, p1, p2, {id1: p1, id2: p2})
                key2 = read_return_key(p2)
                p1.send("drive 0 0")
                time.sleep(1.0)
                before = read_combat(p1)
                assert before[id1].shots == before[id2].shots == 0

                # Only the mech whose pilot fires does, and both pilots hear of it. What is
                # left in its weapons is for its own pilot alone.
                p2.send("fire")
                time.sleep(1.0)
                seen_by_1, seen_by_2 = read_combat(p1), read_combat(p2)
                assert seen_by_1[id1].shots == 0 and seen_by_1[id2].shots > 0
                assert seen_by_2[id2].shots > 0
                assert seen_by_2[id2].ammunition > 0 and seen_by_1[id2].ammunition <= 0

                # One press is one press, though its count goes out with every step.
                p2.send("toggle power")
                time.sleep(2.0)
                assert read_combat(p1)[id2].is_shut_down
                shots = read_combat(p1)[id2].shots
                time.sleep(2.0)
                shut_down = read_combat(p1)[id2]
                assert shut_down.is_shut_down and shut_down.shots == shots
                p2.send("crash")
                assert p2.wait_exit() == 3

            # Its pilot finds the mech as it was, and starts it with its first press.
            with join("Bravo", key2) as p2:
                assert parse_joined(p2.read_line()) == id2
                assert p2.read_line().startswith(f"Round Load {gen} ")
                p2.send("loaded")
                assert p2.read_line() == f"Round Active {gen}"
                time.sleep(0.5)
                assert read_combat(p2)[id2].is_shut_down
                p2.send("toggle power")
                time.sleep(3.0)
                assert not read_combat(p1)[id2].is_shut_down
                srv.send("unload")
                assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
        assert not any(line.startswith("World Aborted ") for line in srv.stdout_lines)


class PlaceScore(NamedTuple):
    kills: int
    suicides: int
    respawns: int
    is_destroyed: bool


def read_score(peer: ManagedProcess) -> dict[int, PlaceScore]:
    """The scores by the pilots, as this peer last heard."""
    peer.send("score")
    words = peer.read_line().split()
    assert words[0] == "Score" and len(words) % 5 == 3
    numbers = [int(word) for word in words[3:]]
    return {
        pilot: PlaceScore(kills, suicides, respawns, destroyed == 1)
        for pilot, kills, suicides, respawns, destroyed in (numbers[at : at + 5] for at in range(0, len(numbers), 5))
    }


def read_final_scores(peer: ManagedProcess) -> dict[int, tuple[int, int]]:
    peer.send("final")
    words = peer.read_line().split()
    assert words[0] == "Final" and len(words) % 3 == 1
    numbers = [int(word) for word in words[1:]]
    lines = (numbers[at : at + 3] for at in range(0, len(numbers), 3))
    return {pilot: (kills, suicides) for pilot, kills, suicides in lines}


def wait_for_score(peer: ManagedProcess, is_wanted, timeout_s: float) -> dict[int, PlaceScore]:
    deadline = time.monotonic() + timeout_s
    while True:
        score = read_score(peer)
        has_heard = len(score) > 0  # a peer that has just joined knows no pilots yet
        if has_heard and is_wanted(score):
            return score
        assert time.monotonic() < deadline, f"Still {score}"
        time.sleep(0.1)


def test_match_by_kills(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Two whole matches on one server, each until its first kill."""
    port, env = free_port(), isolated_env(work_dir / "kills_tmp")
    args = [*world_args(port, game_root), "--kill-limit", "1"]
    with ManagedProcess(dev_srv, args, work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                srv.wait_prefix("Players 2/2")
                for _ in range(2):
                    gen = activate(srv, p1, p2, {id1: p1, id2: p2})
                    p1.send("hunt"), p2.send("hunt")
                    result = srv.read_line(timeout_s=FIGHT_S).split()
                    assert result[:3] == ["Round", "Result", str(gen)]
                    assert srv.read_line() == f"World Ended {gen} kill_limit"
                    expect_ended([p1, p2], gen, KILL_LIMIT)
                    final = read_final_scores(p1)
                    assert final == read_final_scores(p2) and set(final) == {id1, id2}
                    totals = {pilot: max(0, kills - suicides) for pilot, (kills, suicides) in final.items()}
                    assert max(totals.values()) >= 1
                    is_draw = totals[id1] == totals[id2]  # both can destroy each other
                    winner = max(totals, key=lambda pilot: totals[pilot])
                    shown = ["draw"] if is_draw else ["winner", str(winner)]
                    assert result[3 : 3 + len(shown)] == shown
                    numbers = [int(word) for word in result[3 + len(shown) :]]
                    assert {numbers[0]: tuple(numbers[1:3]), numbers[3]: tuple(numbers[4:6])} == final
                    assert srv.read_line() == "World Idle"


def test_mechs_come_back(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "respawn_tmp")

    def join(name: str, *key: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *key], work_dir)

    args = [*world_args(port, game_root), "--kill-limit", "unlimited", "--time-limit", "unlimited"]
    with ManagedProcess(dev_srv, args, work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with join("Alpha") as p1:
            id1 = parse_joined(p1.read_line())
            with join("Bravo") as p2:
                id2 = parse_joined(p2.read_line())
                srv.wait_prefix("Players 2/2")
                gen = activate(srv, p1, p2, {id1: p1, id2: p2})
                key2 = read_return_key(p2)
                # The second pilot does not even move, so that the first one wins.
                p1.send("hunt")
                p2.send("drive 0 0")
                wait_for_score(p1, lambda score: score[id2].is_destroyed, 2 * FIGHT_S)
                p2.send("crash")
                assert p2.wait_exit() == 3
            time.sleep(RESPAWN_S + LONGEST_FALL_S)
            score = read_score(p1)
            assert score[id2].is_destroyed and score[id2].respawns == 0  # its pilot is away
            kills = score[id1].kills
            assert kills == 1 and score[id2].kills == 0

            with join("Bravo", key2) as p2:
                assert parse_joined(p2.read_line()) == id2
                assert p2.read_line().startswith(f"Round Load {gen} ")
                p2.send("loaded")
                assert p2.read_line() == f"Round Active {gen}"
                p2.send("drive 0 0")
                score = wait_for_score(p2, lambda score: score[id2].respawns == 1, 5.0)
                assert not score[id2].is_destroyed and score[id1].kills == kills

                # Now by its own heat, and this time the pilot stays: seven seconds after
                # the wreck has come to rest.
                p1.send("let go")
                p2.send("overheat")
                wait_for_score(p2, lambda score: score[id2].is_destroyed, FIGHT_S)
                destroyed_at = time.monotonic()
                score = wait_for_score(p2, lambda score: score[id2].respawns == 2, RESPAWN_S + LONGEST_FALL_S)
                assert time.monotonic() - destroyed_at > RESPAWN_S - 1.0
                assert score[id1].kills == kills and score[id2].suicides == 1
                assert read_combat(p2)[id2].ammunition > 0

                # The first pilot leaves for good. Who comes next starts without a score.
                p1.send("leave")
                assert p1.wait_exit() == 0
                with join("Carol") as p3:
                    id3 = parse_joined(p3.read_line())
                    assert p3.read_line().startswith(f"Round Load {gen} ")
                    p3.send("loaded")
                    assert p3.read_line() == f"Round Active {gen}"
                    p3.send("drive 0 0")
                    score = wait_for_score(p2, lambda score: id3 in score, 5.0)
                    assert score[id3].kills == 0 and score[id2].suicides >= 1
                    srv.send("unload")
                    assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
                    expect_ended([p2, p3], gen, OPERATOR)
                    final = read_final_scores(p2)
                    assert final[id2][0] == 0 and final[id2][1] >= 1 and final[id3] == (0, 0)
        assert not any(line.startswith("World Aborted ") for line in srv.stdout_lines)


def test_round_starts_without_pilots(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Neither pilot can load the map: the round starts without them, and one gets in later."""
    port, env = free_port(), isolated_env(work_dir / "alone_tmp")
    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with (ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1,
              ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2):  # fmt: skip
            id1, id2 = parse_joined(p1.read_line()), parse_joined(p2.read_line())
            srv.wait_prefix("Players 2/2")
            gen, pilots = start_round(srv, {id1: p1, id2: p2})
            key1 = read_return_key(p1)
            p1.send("failed")
            assert srv.wait_prefix("Pilot ") == f"Pilot Load Failed {gen} {id1}"
            p2.send("failed")
            assert srv.wait_prefix("Pilot ") == f"Pilot Load Failed {gen} {id2}"
            assert srv.wait_prefix("Round ", timeout_s=READY_S) == f"Round Active {gen}"

            # A failed pilot restarts its game and tries again.
            p1.send("crash")
            assert p1.wait_exit() == 3
            with ManagedProcess(peer_bin, [str(port), "Alpha", key1], work_dir) as p1_back:
                expect_back_in_round(p1_back, id1, gen, pilots)
                p1_back.send("loaded")
                assert p1_back.read_line() == f"Round Active {gen}"
        srv.send("unload")
        assert srv.wait_prefix("World Ended ") == f"World Ended {gen} operator"
        srv.wait_prefix("World Idle")


class Loadout:
    """A mech as the messages carry it. Its layout is in dedicated_loadout.h."""

    HEAD_BYTES, ITEM_BYTES, WEAPON = 18, 7, 1

    def __init__(self, text: str) -> None:
        data = bytes.fromhex(text)
        self.head = data[: self.HEAD_BYTES - 1]
        items = data[self.HEAD_BYTES :]
        self.items = [items[at : at + self.ITEM_BYTES] for at in range(0, len(items), self.ITEM_BYTES)]
        assert data[self.HEAD_BYTES - 1] == len(self.items)

    @property
    def chassis(self) -> int:
        return self.head[0]

    def without_last_weapon(self) -> str:
        last = max(i for i, item in enumerate(self.items) if item[0] == self.WEAPON)
        return self.with_items(self.items[:last] + self.items[last + 1 :])

    def with_items(self, items: list[bytes]) -> str:
        return (self.head + bytes([len(items)]) + b"".join(items)).hex()


def wait_for_mechs(peer: ManagedProcess, pilots: tuple[int, int]) -> dict[int, tuple[bool, str]]:
    """Waits until the peer knows both pilots' mechs: whether each is the pilot's own choice."""
    deadline = time.monotonic() + SHORT_S
    while True:
        peer.send("mechs")
        words = peer.read_line().split()
        assert words[0] == "Mechs" and len(words) == 1 + 3 * MOST_PLACES
        if (int(words[1]), int(words[4])) == pilots:
            return {int(words[at]): (words[at + 1] == "1", words[at + 2]) for at in (1, 4)}
        assert time.monotonic() < deadline, f"Still {words}"
        time.sleep(0.05)


def test_mech_choice(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Each pilot has the chosen mech if the server allows it, and everybody knows of it."""
    port, env = free_port(), isolated_env(work_dir / "mechs_tmp")
    settings = write_settings(work_dir / "mechs.toml", '''
[mechs]
stock_variants = ["Thor: Primary", "Mad Cat: Primary"]
[maps]
rotation = ["c1mp1"]
''')

    def join(name: str, *key_or_mech: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *key_or_mech], work_dir)

    def expect_mech_lines(gen: int, expected: dict[int, str]) -> None:
        lines = {srv.read_mech_line() for _ in expected}
        wanted = {f"Pilot Mech {gen} {pilot} {mech}" for pilot, mech in expected.items()}
        assert lines == wanted, f"{lines}; err={srv.stderr_lines!r}"

    with ManagedProcess(dev_srv, ["--config", str(settings), *plain_world_args(port, game_root)], work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with join("Bravo") as p2:
            id2 = parse_joined(p2.read_line())
            with join("Alpha") as p1:
                id1 = parse_joined(p1.read_line())
                srv.wait_prefix("Players 2/2")
                peers = {id1: p1, id2: p2}

                # Without a choice: the heaviest mech that this server allows.
                gen, pilots = start_round(srv, peers)
                p1.send("loaded")
                p2.send("loaded")
                expect_mech_lines(gen, {id1: "replaced Madcat", id2: "replaced Madcat"})
                for program in (srv, p1, p2):
                    assert program.wait_prefix("Round Active ", timeout_s=READY_S) == f"Round Active {gen}"
                mechs = wait_for_mechs(p1, pilots)
                assert mechs == wait_for_mechs(p2, pilots) and mechs[id1] == mechs[id2]
                assert not mechs[id1][0] and Loadout(mechs[id1][1]).chassis == MAD_CAT
                stock = Loadout(mechs[id1][1])

                # A choice during the round is for the next one. One of the two is forbidden.
                own_mech = stock.without_last_weapon()
                p1.send(f"choose {own_mech}")
                p2.send(f"choose {stock.with_items(stock.items + stock.items[-1:] * 20)}")
                time.sleep(PERSIST_S)
                srv.assert_no_mech_line()
                assert wait_for_mechs(p2, pilots) == mechs
                srv.send("unload")
                assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
                expect_ended([p1, p2], gen, OPERATOR)
                assert srv.read_line() == "World Idle"

                gen = activate(srv, p1, p2, peers)
                pilots = parse_loading([line for line in srv.stdout_lines if line.startswith("World Loading ")][-1], {id1, id2})[1]
                expect_mech_lines(gen, {id1: "chosen Madcat", id2: "replaced Madcat"})
                expected = {id1: (True, own_mech), id2: mechs[id2]}
                assert wait_for_mechs(p1, pilots) == expected == wait_for_mechs(p2, pilots)

                # Whoever comes back is told again.
                key1 = read_return_key(p1)
                p1.send("crash")
                assert p1.wait_exit() == 3
            with join("Alpha", key1) as p1:
                expect_back_in_round(p1, id1, gen, pilots)
                assert wait_for_mechs(p1, pilots) == expected
                p1.send("loaded")
                assert p1.read_line() == f"Round Active {gen}"
                srv.assert_no_mech_line()
                p1.send("leave")
                assert p1.wait_exit() == 0

            # A new pilot does not inherit the mech. The own one comes some seconds later,
            # and nobody gets a point for the old one.
            with join("Charlie", own_mech) as p3:
                id3 = parse_joined(p3.read_line())
                now = tuple(id3 if pilot == id1 else pilot for pilot in pilots)
                assert p3.read_line() == f"Round Load {gen} {MAP_KEY} {now[0]} {now[1]}"
                p3.send("loaded")
                assert p3.read_line() == f"Round Active {gen}"
                expect_mech_lines(gen, {id3: "chosen Madcat"})
                expected = {id3: (True, own_mech), id2: mechs[id2]}
                assert wait_for_mechs(p3, now) == expected == wait_for_mechs(p2, now)
                p3.send("drive 0 0")
                score = wait_for_score(p3, lambda score: id3 in score and score[id3].is_destroyed, SHORT_S)
                assert score[id3].respawns == 0
                score = wait_for_score(p3, lambda score: score[id3].respawns == 1, RESPAWN_S + LONGEST_FALL_S)
                assert not score[id3].is_destroyed
                assert all(place.kills == 0 and place.suicides == 0 for place in score.values())
                srv.send("unload")
                assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
                assert srv.read_line() == "World Idle"


def test_new_pilots_without_respawns(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Who comes before the start plays at once, who comes later watches until the next round."""
    port, env = free_port(), isolated_env(work_dir / "one_life_tmp")

    def join(name: str, *mech: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *mech], work_dir)

    with ManagedProcess(dev_srv, [*world_args(port, game_root), "--no-respawn"], work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with join("Bravo") as p2:
            id2 = parse_joined(p2.read_line())
            with join("Alpha") as p1:
                id1 = parse_joined(p1.read_line())
                srv.wait_prefix("Players 2/2")
                gen, pilots = start_round(srv, {id1: p1, id2: p2})
                own_mech = Loadout(wait_for_mechs(p2, pilots)[id1][1]).without_last_weapon()
                p1.send("leave")
                assert p1.wait_exit() == 0
            # The round waits for p2, who has not loaded the map yet.
            with join("Charlie", own_mech) as p3:
                id3 = parse_joined(p3.read_line())
                pilots = tuple(id3 if pilot == id1 else pilot for pilot in pilots)
                assert wait_for_mechs(p2, pilots)[id3] == (True, own_mech)
                assert p3.read_line().startswith(f"Round Load {gen} ")
                for peer in (p2, p3):
                    peer.send("loaded")
                    peer.send("drive 0 0")
                for peer in (p2, p3):
                    assert peer.read_line() == f"Round Active {gen}"
                time.sleep(1.0)
                score = read_score(p3)
                assert not score[id3].is_destroyed and score[id3].respawns == 0
                p3.send("leave")
                assert p3.wait_exit() == 0
            with join("Dora", own_mech) as p4:
                id4 = parse_joined(p4.read_line())
                wait_answer(p4, "lobby", lambda lobby: lobby[3:] == [id2, 0, id4, 0])
                p4.send("ready")
                wait_answer(p4, "lobby", lambda lobby: lobby[3:] == [id2, 0, id4, 1])
                p4.assert_quiet(PERSIST_S)
                score = wait_for_score(p2, lambda score: set(score) == {id2}, LONGEST_FALL_S)
                assert score[id2].kills == 0 and not score[id2].is_destroyed
                assert not any(line.startswith("World Ended ") for line in srv.stdout_lines)
                srv.send("unload")
                assert srv.wait_prefix("World Ended ") == f"World Ended {gen} operator"
                srv.wait_prefix("World Idle")
                expect_ended([p2], gen, OPERATOR)
                activate(srv, p2, p4, {id2: p2, id4: p4})


def test_many_pilots(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Eight pilots: they start together, come and go, and the next map fits their number."""
    port, env = free_port(), isolated_env(work_dir / "many_tmp")
    settings = write_settings(work_dir / "many.toml", '''
[mechs]
stock_variants = ["Mad Cat: Primary"]
[maps]
rotation = ["c1mp1"]
fit_players = true
''')
    args = ["--config", str(settings), "--bind", "127.0.0.1", "--port", str(port), "--max-players", "8",
            "--game-dir", str(game_root), "--manual-start"]
    peers: dict[int, ManagedProcess] = {}

    def add_pilot(name: str) -> int:
        peer = stack.enter_context(ManagedProcess(peer_bin, [str(port), name], work_dir))
        pilot = parse_joined(peer.read_line())
        peers[pilot] = peer
        return pilot

    def expect_everywhere(line: str) -> None:
        for peer in peers.values():
            assert peer.read_line(timeout_s=READY_S) == line

    with ManagedProcess(dev_srv, args, work_dir, env) as srv, contextlib.ExitStack() as stack:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/8"
        first = [add_pilot(f"Pilot {number}") for number in range(1, 7)]
        srv.wait_prefix("Players 6/8")
        srv.send("load")
        words = srv.wait_prefix("World ").split()
        assert words[1] == "Loading" and [int(word) for word in words[3:]] == first
        gen = int(words[2])
        expect_everywhere(f"Round Load {gen} {MAP_KEY} {' '.join(map(str, first))}")
        for peer in peers.values():
            peer.send("loaded")
        ready = srv.wait_prefix("World Ready ", timeout_s=READY_S).split()
        assert [int(word) for word in ready[3::4]] == first
        expect_everywhere(f"Round Active {gen}")
        assert srv.read_line() == f"Round Active {gen}"

        # One leaves, and its place stays empty. Two more come, into places of their own.
        left = first[2]
        peers.pop(left).send("leave")
        assert srv.wait_prefix("Pilot ") == f"Pilot Away {gen} {left}"
        assert srv.read_line() == f"Pilot Left {gen} {left}"
        for peer in peers.values():
            peer.send("drive 0 0")
        wait_for_score(peers[first[0]], lambda score: left not in score, RESPAWN_S + LONGEST_FALL_S)
        by_place = [pilot if pilot != left else 0 for pilot in first] + [0, 0]
        for place in (6, 7):
            pilot = by_place[place] = add_pilot(f"Pilot {place + 1}")
            in_round = " ".join(str(other) for other in by_place if other != 0)
            assert peers[pilot].read_line() == f"Round Load {gen} {MAP_KEY} {in_round}"
            assert srv.wait_prefix("Pilot ") == f"Pilot Joined {gen} {pilot}"
            peers[pilot].send("loaded")
            assert peers[pilot].read_line() == f"Round Active {gen}"
        # Each in a mech at once, and now the empty place is the only one left.
        score = wait_for_score(peers[first[0]], lambda score: set(peers) == set(score), SHORT_S)
        assert not any(mech.is_destroyed or mech.respawns for mech in score.values())
        pilot = by_place[2] = add_pilot("Pilot 9")
        assert peers[pilot].read_line() == f"Round Load {gen} {MAP_KEY} {' '.join(map(str, by_place))}"
        assert srv.wait_prefix("Pilot ") == f"Pilot Joined {gen} {pilot}"
        peers[pilot].send("loaded")
        assert peers[pilot].read_line() == f"Round Active {gen}"
        peers[pilot].send("drive 0 0")  # no mech comes for somebody who is not there
        wait_for_score(peers[pilot], lambda score: pilot in score and not score[pilot].is_destroyed, RESPAWN_S + LONGEST_FALL_S)
        assert_full(peer_bin, port, "Pilot 10", work_dir)

        # A kill is that pilot's who made it, and all hear the same.
        for peer in peers.values():
            peer.send("hunt")
        wait_for_score(peers[first[0]], lambda score: sum(mech.kills for mech in score.values()) >= 1, 2 * FIGHT_S)
        srv.send("unload")
        assert srv.wait_prefix("World Ended ") == f"World Ended {gen} operator"
        expect_everywhere(f"Round Ended {gen} {OPERATOR}")
        finals = [read_final_scores(peer) for peer in peers.values()]
        assert all(final == finals[0] for final in finals) and set(finals[0]) == set(peers)
        srv.close_stdin()
        assert srv.wait_exit() == 0
        assert len(srv.stderr_lines) == 0, srv.stderr_lines


def wait_answer(peer: ManagedProcess, question: str, is_expected) -> list[int]:
    """Asks the peer again and again until its answer's numbers are as expected."""
    deadline = time.monotonic() + SHORT_S
    while True:
        peer.send(question)
        numbers = [int(word) for word in peer.read_line().split()[1:]]
        if is_expected(numbers):
            return numbers
        assert time.monotonic() < deadline, f"{question}: {numbers}"
        time.sleep(0.05)


def test_lobby_start(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """The timer starts the rounds, READY shortens it, and a stuck load holds up nobody for long."""
    port, env = free_port(), isolated_env(work_dir / "lobby_tmp")
    settings = write_settings(work_dir / "lobby.toml", f"""
[server]
address = "127.0.0.1"
port = {free_port()}
max_players = 2
[start]
timer_seconds = 8
ready_seconds = 2
load_stall_seconds = 10
[mechs]
stock_variants = ["Mad Cat: Primary"]
[maps]
rotation = ["c1mp1"]
""")  # fmt: skip
    with ManagedProcess(dev_srv, ["--config", str(settings), "--port", str(port), "--game-dir", str(game_root)], work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            assert srv.read_line() == "Players 1/2"
            p1.send("ready")  # alone, that starts nothing
            wait_answer(p1, "lobby", lambda lobby: lobby == [2, 0, 0, id1, 1])
            srv.assert_quiet(3)
            # A game that knows no rounds would keep the others from playing for ever.
            with ManagedProcess(peer_bin, [str(port), "Old", "v1"], work_dir) as old:
                old_id = parse_joined(old.read_line())
                assert srv.read_line() == "Players 2/2"
                srv.assert_quiet(5)  # it starts no timer either
                dropped = {srv.read_line(timeout_s=20), srv.read_line()}
                assert dropped == {f"Pilot Dropped {old_id} other_version", "Players 1/2"}
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                assert srv.read_line() == "Players 2/2" and srv.read_line() == "Lobby Timer 8"
                lobby = wait_answer(p2, "lobby", lambda lobby: lobby[1:2] == [1])
                assert 5000 < lobby[2] <= 8000 and lobby[3:] == [id1, 1, id2, 0]
                p2.send("ready")
                assert srv.read_line() == "Lobby Timer 2"
                p1.send("not ready")
                assert srv.read_line() in ("Lobby Timer 8", "Lobby Timer 7", "Lobby Timer 6")
                p1.send("ready")
                assert srv.read_line() == "Lobby Timer 2"
                pressed_at = time.monotonic()
                gen, pilots = parse_loading(srv.read_line(), {id1, id2})
                assert 1 < time.monotonic() - pressed_at < 4
                for peer in (p1, p2):
                    assert peer.read_line() == f"Round Load {gen} {MAP_KEY} {pilots[0]} {pilots[1]}"

                # Each sees how far the other one is. The slow one is waited for.
                p2.send("loading 12")
                p1.send("loaded")
                verify_ready(srv.read_line(timeout_s=READY_S), gen, pilots)
                loads = {pilots[0]: 0, pilots[1]: 3}  # where each pilot's numbers begin
                wait_answer(p1, "loads", lambda n: len(n) == 6 and n[loads[id1] + 1] == 1 and n[loads[id2] + 1 :][:2] == [0, 50])
                srv.assert_quiet(5)
                p2.send("loaded")
                for program in (srv, p1, p2):
                    assert program.read_line(timeout_s=20) == f"Round Active {gen}"
                srv.send("unload")
                assert srv.read_line() == f"World Ended {gen} operator" and srv.read_line() == "World Idle"
                expect_ended([p1, p2], gen, OPERATOR)

                # Nobody is ready any more. The full time passes, and the next round comes.
                assert srv.read_line() == "Lobby Timer 8"
                wait_answer(p1, "lobby", lambda lobby: lobby[3:] == [id1, 0, id2, 0])
                gen, pilots = parse_loading(srv.read_line(), {id1, id2})
                for peer in (p1, p2):
                    assert peer.read_line() == f"Round Load {gen} {MAP_KEY} {pilots[0]} {pilots[1]}"
                p1.send("loaded")
                # Nothing is heard of p2's load although the connection works. On a
                # slow disk, the world itself takes longer than the 10 s until then.
                stuck, ready = sorted(srv.read_line(timeout_s=READY_S) for _ in range(2))
                assert stuck == f"Pilot Load Stuck {gen} {id2}"
                verify_ready(ready, gen, pilots)
                assert srv.read_line() == f"Round Active {gen}" == p1.read_line()
                p2.send("loaded")
                assert p2.read_line() == f"Round Active {gen}"  # better late than never
                srv.send("unload")
                assert srv.read_line() == f"World Ended {gen} operator" and srv.read_line() == "World Idle"
                expect_ended([p1, p2], gen, OPERATOR)

                # A load that never ends holds up the next round, but not for ever.
                gen, pilots = parse_loading(srv.wait_prefix("World Loading ", timeout_s=20), {id1, id2})
                p1.send("loaded")
                assert srv.wait_prefix("Pilot Load Stuck ", timeout_s=30) == f"Pilot Load Stuck {gen} {id2}"
                srv.wait_prefix("Round Active ")
                srv.send("unload")
                srv.wait_prefix("World Idle")
                srv.assert_quiet(8)
                assert srv.wait_prefix("Pilot Dropped ") == f"Pilot Dropped {id2} still_loading"
                assert srv.read_line() == "Players 1/2"
            with ManagedProcess(peer_bin, [str(port), "Charlie"], work_dir) as p3:
                parse_joined(p3.read_line())
                assert srv.read_line() == "Players 2/2" and srv.read_line() == "Lobby Timer 8"
                p3.send("leave")
                assert p3.wait_exit() == 0 and srv.read_line() == "Players 1/2"
            assert srv.read_line() == "Lobby Timer Stopped"
            srv.assert_quiet(PERSIST_S)
        assert srv.stderr_lines == []


def map_key_of(name: str) -> int:
    """The number the messages use for a map such as c3mp2: chapter 3, folder c3, map 2."""
    folder, number = int(name[1]), int(name[4])
    return number << 8 | {1: 0, 2: 1, 3: 2, 4: 3}[folder]


def has_map(game_root: Path, name: str) -> bool:
    wanted = {"gamez.zbd", "anim.zbd", "reader.zbd", f"readermp{name[4]}.zbd"}
    folders = [f for zbd in game_root.iterdir() if zbd.name.lower() == "zbd" for f in zbd.iterdir()]
    return any(wanted <= {file.name.lower() for file in f.iterdir()} for f in folders if f.name.lower() == name[:2])


def play_one_round(srv: ManagedProcess, peers: dict[int, ManagedProcess], name: str) -> tuple[str, ...]:
    """Loads the map, begins and ends the round, and returns where the first mech started."""
    started = time.monotonic()
    gen, pilots = start_round(srv, peers, map_key_of(name))
    for peer in peers.values():
        peer.send("loaded")
    ready = srv.read_line(timeout_s=READY_S)
    verify_ready(ready, gen, pilots)
    print(f"{name} ready after {time.monotonic() - started:.1f} s")
    for program in (srv, *peers.values()):
        assert program.read_line() == f"Round Active {gen}"
    srv.assert_quiet_except("Next Map ", 1.0)
    srv.send("unload")
    assert srv.wait_prefix("World ") == f"World Ended {gen} operator"
    expect_ended(list(peers.values()), gen, OPERATOR)
    assert srv.read_line() == "World Idle"
    return tuple(ready.split()[4:7])


def test_late_join_next_round(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """With this setting a new pilot waits for the next round, and a lost one still comes back."""
    port, env = free_port(), isolated_env(work_dir / "next_round_tmp")
    settings = write_settings(work_dir / "next_round.toml", '''
[start]
late_join = "next-round"
[mechs]
stock_variants = ["Mad Cat: Primary"]
[maps]
rotation = ["c1mp1"]
''')
    args = ["--config", str(settings), "--bind", "127.0.0.1", "--port", str(port), "--max-players", "3",
            "--game-dir", str(game_root), "--manual-start"]

    def join(name: str, *key: str) -> ManagedProcess:
        return ManagedProcess(peer_bin, [str(port), name, *key], work_dir)

    with ManagedProcess(dev_srv, args, work_dir, env) as srv, join("Alpha") as p1:
        id1 = parse_joined(p1.read_line())
        with join("Bravo") as p2:
            id2 = parse_joined(p2.read_line())
            srv.wait_prefix("Players 2/3")
            gen = activate(srv, p1, p2, {id1: p1, id2: p2})
            key2 = read_return_key(p2)
            p2.send("crash")
            assert p2.wait_exit() == 3
        with join("Charlie") as p3, join("Bravo", key2) as p2:
            id3 = parse_joined(p3.read_line())
            assert parse_joined(p2.read_line()) == id2
            assert p2.read_line().startswith(f"Round Load {gen} ")
            p2.send("loaded")
            assert p2.read_line() == f"Round Active {gen}"
            p3.assert_quiet(PERSIST_S)
            wait_answer(p3, "lobby", lambda lobby: lobby[3:] == [id1, 0, id2, 0, id3, 0])
            assert set(read_score(p1)) == {id1, id2}
            # When everybody has gone, the one who waits must not wait for an empty round.
            for peer in (p1, p2):
                peer.send("leave")
                assert peer.wait_exit() == 0
            assert srv.wait_prefix("World Ended ") == f"World Ended {gen} everybody_left"
            srv.wait_prefix("World Idle")
            with join("Dora") as p4:
                id4 = parse_joined(p4.read_line())
                activate(srv, p3, p4, {id3: p3, id4: p4})


def test_map_rotation(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """Every map in turn, then what the operator chooses, and a map whose files are not there."""
    names = ["c1mp1", "c1mp2", "c2mp1", "c2mp2", "c3mp1", "c3mp2", "c3mp3", "c3mp4", "c4mp1", "c4mp2"]
    present = [name for name in names if has_map(game_root, name)]
    print(f"maps with files here: {present}")
    assert "c1mp1" in present and len(present) > 1
    port, env = free_port(), isolated_env(work_dir / "maps_tmp")
    rotation = ", ".join(f'"{name}"' for name in present)
    settings = write_settings(work_dir / "maps.toml", f"[maps]\nrotation = [{rotation}]\n")
    with ManagedProcess(dev_srv, ["--config", str(settings), *plain_world_args(port, game_root)], work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        srv.send("maps")
        assert srv.read_line() == "Maps sequential " + " ".join(present)
        assert srv.read_line() == "Next Map c1mp1"
        srv.send("map c9mp9")
        assert srv.read_line() == "World Rejected unknown_map"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1, ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
            peers = {parse_joined(p1.read_line()): p1, parse_joined(p2.read_line()): p2}
            srv.wait_prefix("Players 2/2")
            starts = set()
            for name in present:
                wait_answer(p1, "map", lambda key, name=name: key == [map_key_of(name)])
                starts.add(play_one_round(srv, peers, name))
            assert len(starts) == len(present)  # so the world really was on another map each time
            wait_answer(p2, "map", lambda key: key == [map_key_of(present[0])])

            # The operator's map comes first, and the one that was due comes after it.
            srv.send(f"map {present[-1]}")
            assert srv.read_line() == f"Next Map {present[-1]}"
            wait_answer(p2, "map", lambda key: key == [map_key_of(present[-1])])
            play_one_round(srv, peers, present[-1])
            wait_answer(p2, "map", lambda key: key == [map_key_of(present[0])])
        srv.close_stdin()
        assert srv.wait_exit() == 0 and srv.stderr_lines == []

    # Without the files of a map in its rotation, a server does not start at all.
    partial = work_dir / "one_map"
    for file in ("gamez.zbd", "anim.zbd", "reader.zbd", "readermp1.zbd"):
        (partial / "zbd" / "c1").mkdir(parents=True, exist_ok=True)
        (partial / "zbd" / "c1" / file).write_bytes(b"x")
    args = ["--config", str(write_settings(work_dir / "two.toml", '[maps]\nrotation = ["c1mp1", "c4mp2"]\n')), *plain_world_args(port, partial)]
    refused = run_short(dev_srv, args, work_dir, pipe_stdin=True)
    assert refused.returncode != 0 and "Mech3Msg.dll" in refused.stderr
    for file in (partial / "Mech3Msg.dll", partial / "zbd" / "reader.zbd"):
        file.write_bytes(b"x")
    refused = run_short(dev_srv, args, work_dir, pipe_stdin=True)
    assert refused.returncode != 0 and "c4mp2" in refused.stderr


def make_game_with_broken_map(game_root: Path, root: Path) -> None:
    """All that c1mp1 needs, and files for c2mp1 that are there but cannot be loaded."""
    zbd = next(path for path in game_root.iterdir() if path.name.lower() == "zbd")
    folder = next(path for path in zbd.iterdir() if path.name.lower() == "c1")
    (root / "zbd" / "c1").mkdir(parents=True)
    (root / "zbd" / "c2").mkdir()
    shutil.copy2(next(path for path in game_root.iterdir() if path.name.lower() == "mech3msg.dll"), root)
    for path in zbd.iterdir():
        if path.name.lower() in ("interp.zbd", "mechlib.zbd", "motion.zbd", "reader.zbd"):
            shutil.copy2(path, root / "zbd")
    for path in folder.iterdir():
        if path.name.lower() in ("gamez.zbd", "anim.zbd", "reader.zbd", "readermp1.zbd"):
            shutil.copy2(path, root / "zbd" / "c1")
            (root / "zbd" / "c2" / path.name.lower()).write_bytes(b"broken")


def test_broken_map(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """A map that cannot be loaded is skipped. With no other one, the automatic starts stop."""
    root = work_dir / "broken_game"
    make_game_with_broken_map(game_root, root)
    both = write_settings(work_dir / "both.toml", '[maps]\nrotation = ["c2mp1", "c1mp1"]\n')
    port, env = free_port(), isolated_env(work_dir / "broken_tmp")
    with ManagedProcess(dev_srv, ["--config", str(both), *plain_world_args(port, root)], work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1, ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
            peers = {parse_joined(p1.read_line()): p1, parse_joined(p2.read_line()): p2}
            srv.wait_prefix("Players 2/2")
            gen, _ = start_round(srv, peers, map_key_of("c2mp1"))
            assert srv.wait_prefix("World Failed ", timeout_s=READY_S).startswith(f"World Failed {gen} ")
            after_failure = {srv.read_line(), srv.read_line()}
            assert after_failure == {"World Idle", "Next Map c1mp1"}, after_failure
            for peer in peers.values():
                assert peer.read_line() == f"Round Ended {gen} {SERVER_WORLD_FAILED}"
                peer.send("loaded")  # until then the server keeps the next round waiting

            # A round that the operator ends while it loads does not use the map up.
            gen, _ = start_round(srv, peers, map_key_of("c1mp1"))
            srv.send("unload")
            srv.wait_prefix("World Idle")
            for peer in peers.values():
                assert peer.read_line() == f"Round Ended {gen} {OPERATOR}"
                peer.send("loaded")
            play_one_round(srv, peers, "c1mp1")
            wait_answer(p1, "map", lambda key: key == [map_key_of("c2mp1")])

    only_broken = write_settings(work_dir / "broken.toml", '[start]\ntimer_seconds = 5\n[maps]\nrotation = ["c2mp1"]\n')
    port = free_port()
    args = ["--config", str(only_broken), *plain_world_args(port, root)]
    args.remove("--manual-start")
    with ManagedProcess(dev_srv, args, work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1, ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
            ids = {parse_joined(p1.read_line()), parse_joined(p2.read_line())}
            for _ in range(3):
                srv.wait_prefix("World Failed ", timeout_s=READY_S)
                for peer in (p1, p2):
                    assert peer.read_line().startswith("Round Load ")
                    assert peer.read_line().startswith("Round Ended ")
                    peer.send("loaded")
            srv.wait_prefix("Map Rotation Stopped")
            wait_answer(p1, "lobby", lambda lobby: lobby[:3] == [0, 0, 0])
            srv.assert_quiet_except("World Idle", 7)
            # The operator's map gives the server a new chance.
            srv.send("map c1mp1")
            assert srv.wait_prefix("Next Map ") == "Next Map c1mp1"
            gen, _ = parse_loading(srv.wait_prefix("World Loading ", timeout_s=20), ids)
            for peer in (p1, p2):
                peer.send("loaded")
            assert srv.wait_prefix("Round Active ", timeout_s=READY_S) == f"Round Active {gen}"
            srv.send("unload")
            srv.wait_prefix("World Idle")


def expect_silent_pilot_dropped(srv: ManagedProcess, silent: ManagedProcess, state: str) -> None:
    started = time.monotonic()
    silent.send("silent 40")
    srv.wait_prefix("Players 1/2", timeout_s=SILENCE_LIMIT_S + SILENCE_MARGIN_S)
    waited = time.monotonic() - started
    print(f"silent pilot dropped after {waited:.1f} s while {state}")
    assert waited > SILENCE_LIMIT_S - 2


def test_silent_peers(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    port, env = free_port(), isolated_env(work_dir / "silent_tmp")
    with ManagedProcess(dev_srv, world_args(port, game_root), work_dir, env) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Slow"], work_dir) as slow:
            slow_id = parse_joined(slow.read_line())
            srv.wait_prefix("Players 1/2")
            with ManagedProcess(peer_bin, [str(port), "Prompt"], work_dir) as prompt:
                peers = {parse_joined(prompt.read_line()): prompt, slow_id: slow}
                srv.wait_prefix("Players 2/2")

                # A load may take longer than the limit, because the client keeps answering.
                gen, pilots = start_round(srv, peers)
                started = time.monotonic()
                prompt.send("loaded")
                slow.send(f"loading {LONG_LOAD_S}")
                slow.send("loaded")
                verify_ready(srv.read_line(timeout_s=READY_S), gen, pilots)
                for program in (srv, prompt, slow):
                    assert program.read_line(timeout_s=LONG_LOAD_S + SHORT_S) == f"Round Active {gen}"
                assert time.monotonic() - started >= LONG_LOAD_S - 1

                # A short freeze is forgiven, a long one is not.
                prompt.send(f"silent {ALLOWED_SILENCE_S}")
                srv.assert_quiet(ALLOWED_SILENCE_S + 1)
                expect_silent_pilot_dropped(srv, prompt, "active")
                assert srv.read_line() == f"Pilot Away {gen} {(set(pilots) - {slow_id}).pop()}"
                srv.assert_quiet(PERSIST_S)
                srv.send("unload")
                assert srv.read_line() == f"World Ended {gen} operator"
                expect_ended([slow], gen, OPERATOR)
                assert srv.read_line() == "World Idle"

            with ManagedProcess(peer_bin, [str(port), "Crash"], work_dir) as crash:
                crash_id = parse_joined(crash.read_line())
                srv.wait_prefix("Players 2/2")
                gen, _ = start_round(srv, {crash_id: crash, slow_id: slow})
                slow.send("loaded")
                expect_silent_pilot_dropped(srv, crash, "loading")
                assert srv.wait_prefix("Pilot Away ") == f"Pilot Away {gen} {crash_id}"
                assert slow.read_line() == f"Round Active {gen}"
                srv.send("unload")  # its world has to be gone before its folder is
                srv.wait_prefix("World Idle")


def stage_server(dev_srv: Path, world_bin: Path, stage_dir: Path) -> Path:
    """Copies the server, with world_bin as the world program that it starts."""
    stage_dir.mkdir(parents=True, exist_ok=True)
    staged = stage_dir / dev_srv.name
    shutil.copy2(dev_srv, staged)
    shutil.copy2(world_bin, stage_dir / WORLD_NAME)
    for dll in (dev_srv.parent.glob("*.dll") if os.name == "nt" else ()):
        shutil.copy2(dll, stage_dir / dll.name)
    return staged


class HeldProgram:
    """Makes the operating system hold every start of a program until release().

    This is what a virus scanner can do to a new file. It needs no help from the
    server: Windows and Linux both let the holder of a file lease (an "oplock"
    on Windows) delay whoever opens the file next.
    """

    def __init__(self, program: Path) -> None:
        self._program = program
        self._handle = None

    def __enter__(self) -> HeldProgram:
        if os.name == "nt":
            self._take_windows_oplock()
        else:
            import fcntl

            # The kernel tells the holder with SIGIO, which would end this test.
            signal.signal(signal.SIGIO, lambda *_: None)
            self._handle = os.open(self._program, os.O_RDONLY)
            fcntl.fcntl(self._handle, fcntl.F_SETLEASE, fcntl.F_WRLCK)
        return self

    def _take_windows_oplock(self) -> None:
        from ctypes import wintypes

        class Overlapped(ctypes.Structure):
            _fields_ = [("Internal", ctypes.c_void_p), ("InternalHigh", ctypes.c_void_p),
                        ("Offset", ctypes.c_uint64), ("hEvent", wintypes.HANDLE)]

        k32 = self._k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                                    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        k32.CreateFileW.restype = wintypes.HANDLE
        k32.CreateEventW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.BOOL, wintypes.LPCWSTR]
        k32.CreateEventW.restype = wintypes.HANDLE
        k32.DeviceIoControl.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
                                        ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(Overlapped)]
        k32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        k32.CloseHandle.argtypes = [wintypes.HANDLE]
        generic_read, share_all, open_existing, overlapped_io = 0x80000000, 7, 3, 0x40000000
        request_batch_oplock, io_pending = 0x00090008, 997

        self._event = k32.CreateEventW(None, True, False, None)
        self._overlapped = Overlapped(hEvent=self._event)
        deadline = time.monotonic() + SHORT_S
        while True:  # refused while anything, such as a virus scanner, has the new copy open
            self._handle = k32.CreateFileW(str(self._program), generic_read, share_all, None, open_existing, overlapped_io, None)
            assert self._handle != ctypes.c_void_p(-1).value, f"CreateFileW error {ctypes.get_last_error()}"
            done = k32.DeviceIoControl(self._handle, request_batch_oplock, None, 0, None, 0, None, ctypes.byref(self._overlapped))
            error = ctypes.get_last_error()
            if not done and error == io_pending:
                return
            self.release()
            assert time.monotonic() < deadline, f"No oplock on {self._program}: error {error}"
            time.sleep(0.1)

    def wait_until_held(self) -> None:
        """Waits until a start of the program is really being held."""
        deadline = time.monotonic() + SHORT_S
        while not self._is_holding():
            assert time.monotonic() < deadline, "Nothing tried to start the program"
            time.sleep(0.05)

    def _is_holding(self) -> bool:
        if os.name == "nt":
            return self._k32.WaitForSingleObject(self._event, 0) == 0
        import fcntl

        # During a hold this is what the lease has to become, no longer what it is.
        return fcntl.fcntl(self._handle, fcntl.F_GETLEASE) != fcntl.F_WRLCK

    def release(self) -> None:
        if self._handle is None:
            return
        if os.name == "nt":
            self._k32.CloseHandle(self._handle)
        else:
            os.close(self._handle)
        self._handle = None

    def __exit__(self, exc_type, exc, tb) -> None:
        self.release()


def expect_nothing_running(stage_dir: Path, server_pid: int) -> None:
    """The server has exited; no process that it started may be left."""
    if os.name == "nt":
        left = list_world_children(server_pid)
    else:
        # Linux gives orphans a new parent, so look for the programs instead.
        left = []
        for exe in Path("/proc").glob("[0-9]*/exe"):
            try:
                if Path(os.readlink(exe)).parent == stage_dir:
                    left.append(int(exe.parent.name))
            except OSError:
                continue
    assert left == [], f"Left running: {left}"


def test_slow_world_start(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    """The server keeps serving its players while the system holds the world's start."""
    staged = stage_server(dev_srv, dev_srv.parent / WORLD_NAME, work_dir / "slow_stage")
    world_bin, scratch, port = staged.parent / WORLD_NAME, work_dir / "slow_tmp", free_port()
    with ManagedProcess(staged, world_args(port, game_root), work_dir, isolated_env(scratch)) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1, ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
            peers = {parse_joined(p1.read_line()): p1, parse_joined(p2.read_line()): p2}
            srv.wait_prefix("Players 2/2")

            # Held for longer than a client waits for a silent server.
            with HeldProgram(world_bin) as held:
                gen, pilots = start_round(srv, peers)
                held.wait_until_held()
                assert_full(peer_bin, port, "Charlie", work_dir)
                srv.send("load")
                assert srv.read_line() == "World Rejected busy"
                p1.send("loaded")
                srv.assert_quiet(SLOW_START_S)
                p1.assert_quiet(PERSIST_S)
                p2.assert_quiet(PERSIST_S)
            verify_ready(srv.read_line(timeout_s=READY_S), gen, pilots)
            p2.send("loaded")
            for program in (srv, p1, p2):
                assert program.read_line() == f"Round Active {gen}"
            srv.assert_quiet(PERSIST_S)  # the world stays once it has started
            srv.send("unload")
            assert srv.read_line() == f"World Ended {gen} operator"
            expect_ended([p1, p2], gen, OPERATOR)
            assert srv.read_line() == "World Idle"

            # Unloaded during the start. No new round before the late world is gone.
            with HeldProgram(world_bin) as held:
                gen, _ = start_round(srv, peers)
                held.wait_until_held()
                srv.send("unload")
                assert srv.read_line() == f"World Ended {gen} operator"
                expect_ended([p1, p2], gen, OPERATOR)
                srv.send("load")
                assert srv.read_line() == "World Rejected busy"
            assert srv.read_line() == "World Idle"
            assert srv.proc is not None and list_world_children(srv.proc.pid) == []
            assert list(scratch.glob("mw3world-*")) == []
            p1.send("loaded")
            p2.send("loaded")

            # A start that fails ends the round, and the next one works.
            away = world_bin.with_name("away")
            world_bin.rename(away)
            gen, _ = start_round(srv, peers)
            assert srv.read_line() == f"World Failed {gen} start_failed"
            expect_ended([p1, p2], gen, SERVER_WORLD_FAILED)
            assert srv.read_line() == "World Idle"
            away.rename(world_bin)
            p1.send("loaded")
            p2.send("loaded")

            # Shut down during the start.
            with HeldProgram(world_bin) as held:
                gen, _ = start_round(srv, peers)
                held.wait_until_held()
                srv.close_stdin()
                expect_ended([p1, p2], gen, SERVER_STOPPING)
                assert srv.wait_exit() == 0 and srv.stderr_lines == []
            time.sleep(PERSIST_S)
            expect_nothing_running(staged.parent, srv.proc.pid)
            assert list(scratch.glob("mw3world-*")) == []


def test_staged_stall(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    staged = stage_server(dev_srv, peer_bin, work_dir / "stage_café_日本")

    scratch_a, port, seen = work_dir / "stall_tmp_café_a", free_port(), set()
    with ManagedProcess(staged, world_args(port, game_root), work_dir, isolated_env(scratch_a)) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            assert srv.read_line() == "Players 1/2"
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                assert srv.read_line() == "Players 2/2"
                t0 = time.monotonic()
                gen1, pid1 = start_stalled(srv, {id1: p1, id2: p2}, scratch_a, seen)
                assert_full(peer_bin, port, "Charlie", work_dir)
                p2.send("leave")
                assert p2.wait_exit() == 0
                assert srv.wait_prefix("Pilot ", no_ready=True) == f"Pilot Away {gen1} {id2}"
                assert srv.read_line() == f"Pilot Left {gen1} {id2}"
            # The place goes to a newcomer. Only the world's own delay ends this round.
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2_new:
                id2_new = parse_joined(p2_new.read_line())
                assert id2_new not in (id1, id2)
                assert p2_new.read_line().startswith(f"Round Load {gen1} {MAP_KEY} ")
                assert srv.wait_prefix("Pilot ", no_ready=True) == f"Pilot Joined {gen1} {id2_new}"
                p2_new.send("loaded")
                ab = srv.wait_prefix("World Aborted ", timeout_s=DEADLINE_S, no_ready=True)
                assert ab == f"World Aborted {gen1} deadline_expired" and time.monotonic() - t0 >= MIN_DEADLINE_S
                expect_ended([p1, p2_new], gen1, DEADLINE)
                srv.wait_prefix("World Idle", no_ready=True)
                assert wait_pid_exit(pid1)
                gen3, pid3 = start_stalled(srv, {id1: p1, id2_new: p2_new}, scratch_a, seen)
                assert gen3 > gen1
                srv.close_stdin()
                assert srv.wait_exit() == 0 and srv.stderr_lines == [] and wait_pid_exit(pid3)

    scratch_b, port_b = work_dir / "stall_tmp_café_b", free_port()
    with ManagedProcess(staged, world_args(port_b, game_root), work_dir, isolated_env(scratch_b)) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port_b} 0/2"
        with ManagedProcess(peer_bin, [str(port_b), "Alpha"], work_dir) as p1:
            with ManagedProcess(peer_bin, [str(port_b), "Bravo"], work_dir) as p2:
                id1, id2 = parse_joined(p1.read_line()), parse_joined(p2.read_line())
                srv.wait_prefix("Players 2/2")
                _, stalled_pid = start_stalled(srv, {id1: p1, id2: p2}, scratch_b, set())
                assert is_pid_alive(stalled_pid) and srv.proc is not None
                srv.proc.kill()
                srv.proc.wait(timeout=SHORT_S)
                assert wait_pid_exit(stalled_pid)
                assert p1.proc and p1.proc.poll() is None and p2.proc and p2.proc.poll() is None


def main(argv: list[str]) -> int:
    if len(argv) != 5:
        return print(f"Usage: {argv[0]} NORMAL_SERVER DEV_SERVER PEER GAME_ROOT", file=sys.stderr) or 2
    normal_srv, dev_srv, peer_bin, game_root = (Path(p).resolve() for p in argv[1:5])
    if not all(p.is_file() for p in (normal_srv, dev_srv, peer_bin)) or not game_root.is_dir():
        return print("Invalid binary or game root path", file=sys.stderr) or 2
    with tempfile.TemporaryDirectory(prefix="mw3world-test-") as tmp_dir:
        work_dir = Path(tmp_dir) / "work_café_日本"
        work_dir.mkdir(parents=True, exist_ok=True)
        test_cli(normal_srv, dev_srv, game_root, work_dir)
        test_runs_as_a_service(dev_srv, peer_bin, game_root, work_dir)
        test_real_cycles(dev_srv, peer_bin, game_root, work_dir)
        test_kick(dev_srv, peer_bin, game_root, work_dir)
        test_round_ends(dev_srv, peer_bin, game_root, work_dir)
        test_round_outlives_connections(dev_srv, peer_bin, game_root, work_dir)
        test_movement(dev_srv, peer_bin, game_root, work_dir)
        test_weapons(dev_srv, peer_bin, game_root, work_dir)
        test_match_by_kills(dev_srv, peer_bin, game_root, work_dir)
        test_mechs_come_back(dev_srv, peer_bin, game_root, work_dir)
        test_mech_choice(dev_srv, peer_bin, game_root, work_dir)
        test_new_pilots_without_respawns(dev_srv, peer_bin, game_root, work_dir)
        test_many_pilots(dev_srv, peer_bin, game_root, work_dir)
        test_late_join_next_round(dev_srv, peer_bin, game_root, work_dir)
        test_map_rotation(dev_srv, peer_bin, game_root, work_dir)
        test_broken_map(dev_srv, peer_bin, game_root, work_dir)
        test_lobby_start(dev_srv, peer_bin, game_root, work_dir)
        test_round_starts_without_pilots(dev_srv, peer_bin, game_root, work_dir)
        test_silent_peers(dev_srv, peer_bin, game_root, work_dir)
        test_slow_world_start(dev_srv, peer_bin, game_root, work_dir)
        test_staged_stall(dev_srv, peer_bin, game_root, work_dir)
    print("PASS: test_server_world")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
