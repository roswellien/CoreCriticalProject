#!/usr/bin/env python3
"""Process-level integration tests for the headless mw3server binary."""

from __future__ import annotations

import os
import queue
import signal
import socket
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

SHORT_TIMEOUT_S = 5.0
STOP_TIMEOUT_S = 5.0
PERSIST_WAIT_S = 0.35


def allocate_free_loopback_port() -> int:
    """Ask the OS for an unused UDP port on 127.0.0.1."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def run_short(binary: Path, args: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(binary), *args],
        cwd=str(cwd),
        stdin=subprocess.DEVNULL,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=SHORT_TIMEOUT_S,
        check=False,
    )


class ManagedServer:
    """Owns one mw3server child process with bounded pipe readers and cleanup."""

    def __init__(self, binary: Path, args: list[str], cwd: Path) -> None:
        self._binary = binary
        self._args = args
        self._cwd = cwd
        self.proc: subprocess.Popen[str] | None = None
        self._stdout_queue: queue.Queue[str | None] = queue.Queue()
        self._stderr_queue: queue.Queue[str | None] = queue.Queue()
        self.stdout_lines: list[str] = []
        self.stderr_lines: list[str] = []
        self._threads: list[threading.Thread] = []

    def _drain(self, stream, out_queue: queue.Queue[str | None], sink: list[str]) -> None:
        try:
            for raw_line in stream:
                line = raw_line.rstrip("\r\n")
                sink.append(line)
                out_queue.put(line)
        finally:
            out_queue.put(None)

    def __enter__(self) -> ManagedServer:
        creationflags = 0
        if os.name == "nt":
            # Isolate the child in its own console process group so CTRL_BREAK_EVENT
            # targets only this child and never the parent process group.
            creationflags = subprocess.CREATE_NEW_PROCESS_GROUP

        self.proc = subprocess.Popen(
            [str(self._binary), *self._args],
            cwd=str(self._cwd),
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
            creationflags=creationflags,
        )
        assert self.proc.stdout is not None
        assert self.proc.stderr is not None

        for stream, out_queue, sink in (
            (self.proc.stdout, self._stdout_queue, self.stdout_lines),
            (self.proc.stderr, self._stderr_queue, self.stderr_lines),
        ):
            thread = threading.Thread(
                target=self._drain,
                args=(stream, out_queue, sink),
                daemon=True,
            )
            thread.start()
            self._threads.append(thread)
        return self

    def read_stdout_line(self, timeout_s: float = SHORT_TIMEOUT_S) -> str:
        try:
            line = self._stdout_queue.get(timeout=timeout_s)
        except queue.Empty as exc:
            raise AssertionError(
                f"Timed out waiting for mw3server stdout; stderr={self.stderr_lines!r}"
            ) from exc
        if line is None:
            raise AssertionError(
                f"mw3server closed stdout unexpectedly; stderr={self.stderr_lines!r}"
            )
        return line

    def assert_no_extra_stdout(self, wait_s: float) -> None:
        try:
            extra = self._stdout_queue.get(timeout=wait_s)
        except queue.Empty:
            return
        raise AssertionError(f"Unexpected extra stdout line: {extra!r}")

    def stop_gracefully(self) -> tuple[int, str | None]:
        """Stop this child gracefully; return (exit_code, limitation_note)."""
        assert self.proc is not None
        limitation: str | None = None

        if os.name == "nt":
            try:
                self.proc.send_signal(signal.CTRL_BREAK_EVENT)
            except OSError as exc:
                # Headless Windows runners without an attached console reject
                # GenerateConsoleCtrlEvent (e.g. WinError 6); fall back to terminate()
                # on this child only rather than signaling the parent's group.
                limitation = (
                    f"Windows CTRL_BREAK_EVENT unavailable ({exc}); used terminate() fallback"
                )
                self.proc.terminate()
            exit_code = self.proc.wait(timeout=STOP_TIMEOUT_S)
        else:
            self.proc.send_signal(signal.SIGINT)
            exit_code = self.proc.wait(timeout=STOP_TIMEOUT_S)

        self._join_readers()
        return exit_code, limitation

    def _join_readers(self) -> None:
        for thread in self._threads:
            thread.join(timeout=1.0)

    def __exit__(self, exc_type, exc, tb) -> None:
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait(timeout=3.0)
            if self.proc.stdout is not None:
                self.proc.stdout.close()
            if self.proc.stderr is not None:
                self.proc.stderr.close()
        self._join_readers()


def test_help_defaults(binary: Path, cwd: Path) -> None:
    result = run_short(binary, ["--help"], cwd)
    assert result.returncode == 0, f"--help failed: rc={result.returncode} stderr={result.stderr!r}"
    assert result.stderr == "", f"--help wrote to stderr: {result.stderr!r}"
    for token in ("--bind", "127.0.0.1", "--port", "27930", "--max-players", "2", "--help"):
        assert token in result.stdout, f"--help missing {token!r}: {result.stdout!r}"


def test_invalid_arguments(binary: Path, cwd: Path) -> None:
    invalid_cases = [
        ["-h"],
        ["--unknown"],
        ["extra"],
        ["--help", "--port", "27930"],
        ["--port=27930"],
        ["--bind"],
        ["--port"],
        ["--max-players"],
        ["--bind", "127.0.0.1", "--bind", "127.0.0.1"],
        ["--port", "27930", "--port", "27931"],
        ["--max-players", "2", "--max-players", "4"],
        ["--port", "0"],
        ["--port", "65536"],
        ["--port", "-1"],
        ["--port", "+27930"],
        ["--port", "27930abc"],
        ["--port", "027930"],
        ["--port", "99999999999999999999"],
        ["--max-players", "1"],
        ["--max-players", "9"],
        ["--max-players", "-2"],
        ["--max-players", "+2"],
        ["--max-players", "2x"],
        ["--max-players", "02"],
        ["--bind", "0.0.0.0"],
        ["--bind", "0.1.2.3"],
        ["--bind", "224.0.0.1"],
        ["--bind", "239.255.255.250"],
        ["--bind", "240.0.0.1"],
        ["--bind", "255.255.255.255"],
        ["--bind", "localhost"],
        ["--bind", "127.00.0.1"],
        ["--bind", "127.0.0.01"],
        ["--bind", "127.0.1"],
        ["--bind", "127.0.0.1.1"],
        ["--bind", "127.0.0.1."],
        ["--bind", "256.0.0.1"],
        ["--bind", "127.0.0.1:27930"],
    ]

    for args in invalid_cases:
        result = run_short(binary, args, cwd)
        assert result.returncode != 0, f"Expected nonzero exit for {args!r}"
        assert result.stderr.strip() != "", f"Expected stderr message for {args!r}"
        assert "Listening" not in result.stdout, f"Unexpected Listening line for {args!r}"


def test_lifecycle_conflict_and_restart(binary: Path, cwd: Path) -> list[str]:
    limitations: list[str] = []
    port = allocate_free_loopback_port()

    with ManagedServer(
        binary,
        ["--max-players", "4", "--port", str(port), "--bind", "127.0.0.1"],
        cwd,
    ) as server:
        ready = server.read_stdout_line()
        expected_ready = f"Listening 127.0.0.1:{port} 0/4"
        assert ready == expected_ready, f"Expected {expected_ready!r}, got {ready!r}"

        # Server must stay alive with 0 players and emit no extra output.
        server.assert_no_extra_stdout(PERSIST_WAIT_S)
        assert server.proc is not None and server.proc.poll() is None, (
            f"mw3server exited while idle; stderr={server.stderr_lines!r}"
        )

        # A second server on the same loopback port must fail visibly.
        conflict = run_short(
            binary,
            ["--bind", "127.0.0.1", "--port", str(port), "--max-players", "2"],
            cwd,
        )
        assert conflict.returncode != 0, "Expected port conflict to fail nonzero"
        assert conflict.stderr.strip() != "", "Expected port conflict error on stderr"
        assert "Listening" not in conflict.stdout, "Conflicting server printed Listening"
        assert server.proc.poll() is None, "Primary server died during port conflict test"

        exit_code, note = server.stop_gracefully()
        if note is not None:
            limitations.append(note)
        else:
            assert exit_code == 0, f"Expected graceful exit 0, got {exit_code}"
        assert server.stderr_lines == [], f"Unexpected stderr on stop: {server.stderr_lines!r}"

    # Immediate restart on the same loopback port must succeed.
    with ManagedServer(
        binary,
        ["--bind", "127.0.0.1", "--port", str(port), "--max-players", "6"],
        cwd,
    ) as restarted:
        ready = restarted.read_stdout_line()
        expected_ready = f"Listening 127.0.0.1:{port} 0/6"
        assert ready == expected_ready, f"Expected {expected_ready!r}, got {ready!r}"

        exit_code, note = restarted.stop_gracefully()
        if note is not None:
            limitations.append(note)
        else:
            assert exit_code == 0, f"Expected graceful restart exit 0, got {exit_code}"
        assert restarted.stderr_lines == [], (
            f"Unexpected stderr on restarted stop: {restarted.stderr_lines!r}"
        )

    return limitations


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(f"Usage: {argv[0]} PATH_TO_BINARY", file=sys.stderr)
        return 2

    binary = Path(argv[1]).resolve()
    if not binary.is_file():
        print(f"Binary not found: {binary}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="mw3server-test-") as tmp_dir:
        work_dir = Path(tmp_dir)
        test_help_defaults(binary, work_dir)
        test_invalid_arguments(binary, work_dir)
        limitations = test_lifecycle_conflict_and_restart(binary, work_dir)

    for note in dict.fromkeys(limitations):
        print(f"LIMITATION: {note}")
    print("PASS: test_mw3server")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
