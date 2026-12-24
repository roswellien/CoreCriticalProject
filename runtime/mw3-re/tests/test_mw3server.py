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
    for token in (
        "--bind",
        "127.0.0.1",
        "--port",
        "27930",
        "--max-players",
        "2",
        "--check-content",
        "--help",
    ):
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
        ["--check-content"],
        ["--check-content", ""],
        ["--check-content", "dir", "--port", "27930"],
        ["--port", "27930", "--check-content", "dir"],
        ["--check-content", "dir", "--help"],
        ["--check-content", "dir1", "--check-content", "dir2"],
        ["--check-content", "dir", "extra"],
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


def populate_synthetic_tree(root: Path, mixed_case: bool, payload: bytes) -> None:
    zbd_name = "ZBD" if mixed_case else "zbd"
    folders = ("c1", "c2", "c3", "c4")
    files = ("readermp1.zbd", "readermp2.zbd")
    for idx, folder in enumerate(folders):
        for fidx, filename in enumerate(files):
            dir_part = folder.upper() if (mixed_case and idx % 2 == 0) else folder
            file_part = "ReaderMP1.ZBD" if (mixed_case and fidx == 0) else filename
            target = root / zbd_name / dir_part / file_part
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(payload)


def snapshot_tree(root: Path) -> dict[str, bytes]:
    snap: dict[str, bytes] = {}
    for dirpath, _, filenames in os.walk(root):
        for name in filenames:
            full = Path(dirpath) / name
            if not full.is_symlink():
                snap[str(full.relative_to(root))] = full.read_bytes()
    return snap


def test_check_content_offline(binary: Path, cwd: Path) -> list[str]:
    limitations: list[str] = []
    junk_marker = b"SYNTHETIC_JUNK_MARKER_NEVER_PRINT_54321"
    map_ids = ("c1mp1", "c1mp2", "c2mp1", "c2mp2", "c3mp1", "c3mp2", "c4mp1", "c4mp2")

    # Complete mixed-case synthetic tree run while a server already holds a port.
    complete_root = cwd / "content_café_日本"
    populate_synthetic_tree(complete_root, mixed_case=True, payload=junk_marker)
    before = snapshot_tree(complete_root)

    occupied_port = allocate_free_loopback_port()
    with ManagedServer(
        binary,
        ["--bind", "127.0.0.1", "--port", str(occupied_port), "--max-players", "2"],
        cwd,
    ) as server:
        ready = server.read_stdout_line()
        assert ready == f"Listening 127.0.0.1:{occupied_port} 0/2"

        result = run_short(binary, ["--check-content", str(complete_root)], cwd)
        assert result.returncode == 0, (
            f"--check-content failed: rc={result.returncode} out={result.stdout!r} "
            f"err={result.stderr!r}"
        )
        assert result.stderr == "", f"--check-content wrote stderr: {result.stderr!r}"
        for map_id in map_ids:
            assert map_id in result.stdout, f"Missing {map_id!r} in {result.stdout!r}"
        assert "unverified" in result.stdout.lower()
        assert "simulation unavailable" in result.stdout.lower()
        assert "constraints:" in result.stdout.lower()
        assert str(complete_root) not in result.stdout
        assert junk_marker.decode("ascii") not in result.stdout
        assert snapshot_tree(complete_root) == before

        exit_code, note = server.stop_gracefully()
        if note is not None:
            limitations.append(note)
        else:
            assert exit_code == 0

    # Partial tree fails nonzero.
    partial_root = cwd / "content_partial"
    populate_synthetic_tree(partial_root, mixed_case=False, payload=junk_marker)
    (partial_root / "zbd" / "c4" / "readermp2.zbd").unlink()
    partial = run_short(binary, ["--check-content", str(partial_root)], cwd)
    assert partial.returncode != 0, "Expected partial tree to fail nonzero"
    assert "missing inputs" in partial.stdout.lower()
    assert str(partial_root) not in partial.stdout

    # Zero-byte file fails nonzero.
    empty_root = cwd / "content_empty"
    populate_synthetic_tree(empty_root, mixed_case=False, payload=junk_marker)
    (empty_root / "zbd" / "c2" / "readermp1.zbd").write_bytes(b"")
    empty_res = run_short(binary, ["--check-content", str(empty_root)], cwd)
    assert empty_res.returncode != 0, "Expected zero-byte reader to fail nonzero"
    assert "empty" in empty_res.stdout.lower()

    # Symlink fails nonzero when the OS permits symlink creation.
    link_root = cwd / "content_link"
    populate_synthetic_tree(link_root, mixed_case=False, payload=junk_marker)
    outside = cwd / "outside_reader.zbd"
    outside.write_bytes(junk_marker)
    link_target = link_root / "zbd" / "c1" / "readermp2.zbd"
    link_target.unlink()
    try:
        os.symlink(outside, link_target)
    except OSError as exc:
        limitations.append(f"Symlink creation unavailable ({exc}); skipped CLI symlink case")
    else:
        link_res = run_short(binary, ["--check-content", str(link_root)], cwd)
        assert link_res.returncode != 0, "Expected symlink reader to fail nonzero"
        assert "link" in link_res.stdout.lower()

    # Real parent link (Windows junction / POSIX symlink) to a complete synthetic
    # game tree must be rejected across relative, absolute, trailing-slash, and
    # dot forms, while normal relative/absolute paths to the real target succeed.
    parent_case_dir = cwd / "content_parent_link"
    parent_case_dir.mkdir(parents=True, exist_ok=True)
    ancestor_target = parent_case_dir / "ancestor_target"
    real_game = ancestor_target / "game"
    populate_synthetic_tree(real_game, mixed_case=False, payload=junk_marker)
    before_target = snapshot_tree(real_game)

    for ok_arg, ok_cwd in (
        ("ancestor_target/game", parent_case_dir),
        ("./ancestor_target/game/.", parent_case_dir),
        (str(real_game), cwd),
    ):
        ok_res = run_short(binary, ["--check-content", ok_arg], ok_cwd)
        assert ok_res.returncode == 0, (
            f"Normal path {ok_arg!r} failed: rc={ok_res.returncode} "
            f"out={ok_res.stdout!r} err={ok_res.stderr!r}"
        )

    ancestor_link = parent_case_dir / "ancestor_link"
    try:
        if os.name == "nt":
            mklink_res = subprocess.run(
                ["cmd.exe", "/d", "/c", "mklink", "/J", "ancestor_link", "ancestor_target"],
                cwd=str(parent_case_dir),
                stdin=subprocess.DEVNULL,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=SHORT_TIMEOUT_S,
                check=False,
            )
            assert mklink_res.returncode == 0, (
                f"Failed to create test junction: rc={mklink_res.returncode} "
                f"out={mklink_res.stdout!r} err={mklink_res.stderr!r}"
            )
        else:
            os.symlink(ancestor_target, ancestor_link, target_is_directory=True)

        abs_linked_game = str(ancestor_link / "game")
        parent_link_cases = [
            ("ancestor_link/game", parent_case_dir),
            ("ancestor_link/game/", parent_case_dir),
            ("ancestor_link/game/.", parent_case_dir),
            ("ancestor_link/game/..", parent_case_dir),
            (abs_linked_game, cwd),
            (abs_linked_game + os.sep, cwd),
            (abs_linked_game + os.sep + ".", cwd),
        ]
        for bad_arg, bad_cwd in parent_link_cases:
            bad_res = run_short(binary, ["--check-content", bad_arg], bad_cwd)
            assert bad_res.returncode != 0, (
                f"Expected parent-link path {bad_arg!r} to fail nonzero: out={bad_res.stdout!r}"
            )
            assert "link" in bad_res.stdout.lower(), (
                f"Expected link rejection for {bad_arg!r}: out={bad_res.stdout!r}"
            )
            assert str(ancestor_link) not in bad_res.stdout
            assert str(ancestor_target) not in bad_res.stdout
            assert junk_marker.decode("ascii") not in bad_res.stdout
    finally:
        # Remove the link/junction itself without following it so temporary
        # directory cleanup never traverses or deletes through the link.
        if os.path.lexists(ancestor_link):
            if os.name == "nt":
                os.rmdir(ancestor_link)
            else:
                os.unlink(ancestor_link)

    assert not os.path.lexists(ancestor_link)
    assert snapshot_tree(real_game) == before_target

    # Ambiguous case-variant match fails nonzero on case-sensitive filesystems.
    dup_root = cwd / "content_dup"
    populate_synthetic_tree(dup_root, mixed_case=False, payload=junk_marker)
    (dup_root / "zbd" / "c1" / "ReaderMP1.zbd").write_bytes(junk_marker)
    if len(list((dup_root / "zbd" / "c1").iterdir())) == 3:
        dup_res = run_short(binary, ["--check-content", str(dup_root)], cwd)
        assert dup_res.returncode != 0, "Expected ambiguous case match to fail nonzero"
        assert "ambiguous" in dup_res.stdout.lower()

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
        limitations.extend(test_check_content_offline(binary, work_dir))

    for note in dict.fromkeys(limitations):
        print(f"LIMITATION: {note}")
    print("PASS: test_mw3server")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
