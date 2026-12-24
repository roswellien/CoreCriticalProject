#!/usr/bin/env python3
"""Cross-platform loopback integration tests for mw3server --world-check."""

from __future__ import annotations

import ctypes, math, os, queue, shutil, socket, subprocess, sys, tempfile, threading, time
from pathlib import Path

SHORT_S, READY_S, DEADLINE_S, MIN_DEADLINE_S, PERSIST_S = 10.0, 35.0, 75.0, 55.0, 0.35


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

    def _drain(self, stream, out_q, sink: list[str]) -> None:
        try:
            for raw in stream:
                line = raw.rstrip("\r\n")
                if len(sink) < 256:
                    sink.append(line)
                if out_q is not None:
                    out_q.put(line)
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

    def wait_prefix(self, prefix: str, timeout_s: float = SHORT_S, no_ready: bool = False) -> str:
        deadline = time.monotonic() + timeout_s
        while (rem := deadline - time.monotonic()) > 0:
            line = self.read_line(timeout_s=rem)
            assert not (no_ready and line.startswith("World Ready ")), f"Unexpected ready: {line!r}"
            if line.startswith(prefix):
                return line
        raise AssertionError(f"Timeout for {prefix!r}; out={self.stdout_lines!r}")

    def assert_quiet(self, wait_s: float) -> None:
        try:
            raise AssertionError(f"Unexpected stdout: {self._q.get(timeout=wait_s)!r}")
        except queue.Empty:
            return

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
    return ["--bind", "127.0.0.1", "--port", str(port), "--max-players", "2", "--world-check", str(root)]


def start_stalled(srv: ManagedProcess, ids: set[int], scratch: Path, seen: set[int]) -> tuple[int, int]:
    srv.send("load")
    gen, _ = parse_loading(srv.read_line(), ids)
    pid = wait_stall_pid(scratch, seen)
    seen.add(pid)
    return gen, pid


def test_cli(normal_srv: Path, dev_srv: Path, game_root: Path, work_dir: Path) -> None:
    port = free_port()
    p, r = str(port), str(game_root)
    res = run_short(normal_srv, world_args(port, game_root), work_dir, pipe_stdin=True)
    assert res.returncode != 0 and res.stderr.strip() and "Listening" not in res.stdout
    empty = work_dir / "empty_root"
    empty.mkdir(exist_ok=True)
    for args, pipe in (
        (["--port", p, "--max-players", "2", "--world-check", r], True),
        (["--bind", "127.0.0.2", "--port", p, "--max-players", "2", "--world-check", r], True),
        (["--bind", "127.0.0.1", "--port", p, "--world-check", r], True),
        (["--bind", "127.0.0.1", "--port", p, "--max-players", "4", "--world-check", r], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--world-check", r, "--help"], True),
        (["--check-content", r, "--world-check", r], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--world-check", r, "--world-check", r], True),
        (["--bind", "127.0.0.1", "--max-players", "2", "--world-check", ""], True),
        (world_args(port, empty), True),
        (world_args(port, game_root), False),
    ):
        out = run_short(dev_srv, args, work_dir, pipe_stdin=pipe)
        assert out.returncode != 0 and out.stderr.strip() and "Listening" not in out.stdout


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
                # Reject surplus loads in one read and across the byte budget.
                for count in (8, 200):
                    srv.send("bad\n" * count + "load")
                    for _ in range(8):
                        assert srv.read_line() == "World Rejected invalid_command"
                    assert srv.read_line() == "World Rejected command_limit"
                last_gen = 0
                for _ in range(2):
                    srv.send("load")
                    gen, pilots = parse_loading(srv.read_line(), {id1, id2})
                    assert gen > last_gen
                    last_gen = gen
                    verify_ready(srv.read_line(timeout_s=READY_S), gen, pilots)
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


def test_staged_stall(dev_srv: Path, peer_bin: Path, game_root: Path, work_dir: Path) -> None:
    stage_dir = work_dir / "stage_café_日本"
    stage_dir.mkdir(parents=True, exist_ok=True)
    staged = stage_dir / dev_srv.name
    shutil.copy2(dev_srv, staged)
    shutil.copy2(peer_bin, stage_dir / ("mw3world.exe" if os.name == "nt" else "mw3world"))
    for dll in (dev_srv.parent.glob("*.dll") if os.name == "nt" else ()):
        shutil.copy2(dll, stage_dir / dll.name)

    scratch_a, port, seen = work_dir / "stall_tmp_café_a", free_port(), set()
    with ManagedProcess(staged, world_args(port, game_root), work_dir, isolated_env(scratch_a)) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port} 0/2"
        with ManagedProcess(peer_bin, [str(port), "Alpha"], work_dir) as p1:
            id1 = parse_joined(p1.read_line())
            assert srv.read_line() == "Players 1/2"
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2:
                id2 = parse_joined(p2.read_line())
                assert srv.read_line() == "Players 2/2"
                gen1, pid1 = start_stalled(srv, {id1, id2}, scratch_a, seen)
                assert_full(peer_bin, port, "Charlie", work_dir)
                p2.send("leave")
                assert p2.wait_exit() == 0
                assert srv.wait_prefix("World Aborted ", no_ready=True) == f"World Aborted {gen1} roster_changed"
                srv.wait_prefix("World Idle", no_ready=True)
                assert wait_pid_exit(pid1)
            with ManagedProcess(peer_bin, [str(port), "Bravo"], work_dir) as p2_new:
                id2_new = parse_joined(p2_new.read_line())
                assert id2_new not in (id1, id2)
                srv.wait_prefix("Players 2/2", no_ready=True)
                t0 = time.monotonic()
                gen2, pid2 = start_stalled(srv, {id1, id2_new}, scratch_a, seen)
                assert gen2 > gen1
                ab = srv.wait_prefix("World Aborted ", timeout_s=DEADLINE_S, no_ready=True)
                assert ab == f"World Aborted {gen2} deadline_expired" and time.monotonic() - t0 >= MIN_DEADLINE_S
                srv.wait_prefix("World Idle", no_ready=True)
                assert wait_pid_exit(pid2)
                gen3, pid3 = start_stalled(srv, {id1, id2_new}, scratch_a, seen)
                assert gen3 > gen2
                srv.close_stdin()
                assert srv.wait_exit() == 0 and srv.stderr_lines == [] and wait_pid_exit(pid3)

    scratch_b, port_b = work_dir / "stall_tmp_café_b", free_port()
    with ManagedProcess(staged, world_args(port_b, game_root), work_dir, isolated_env(scratch_b)) as srv:
        assert srv.read_line() == f"Listening 127.0.0.1:{port_b} 0/2"
        with ManagedProcess(peer_bin, [str(port_b), "Alpha"], work_dir) as p1:
            with ManagedProcess(peer_bin, [str(port_b), "Bravo"], work_dir) as p2:
                id1, id2 = parse_joined(p1.read_line()), parse_joined(p2.read_line())
                srv.wait_prefix("Players 2/2")
                _, stalled_pid = start_stalled(srv, {id1, id2}, scratch_b, set())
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
        test_real_cycles(dev_srv, peer_bin, game_root, work_dir)
        test_staged_stall(dev_srv, peer_bin, game_root, work_dir)
    print("PASS: test_server_world")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
