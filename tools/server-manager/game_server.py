"""One game server: its program, what is known about it, and its log.

mw3server prints one line for each event and takes commands on its input; both are described
in runtime/mw3-re/docs/dedicated-server.md. It stops when its input closes, so it never
outlives this program.
"""

from __future__ import annotations

import collections
import io
import os
import subprocess
import threading
import time
from pathlib import Path

import server_settings

STOP_TIMEOUT_S = 15
FIRST_RETRY_S = 5
LONGEST_RETRY_S = 60
# A server that ran this long was fine, so its next failure is a new one.
STEADY_AFTER_S = 120
MOST_LOG_LINES = 400
MOST_LINE_BYTES = 4096
MOST_REMEMBERED_NAMES = 200

# What the operator reads when the server refuses a command.
REFUSALS = {
    "busy": "A round is already running.",
    "no_round": "No round is running.",
    "invalid_roster": "A round needs at least 2 players.",
    "client_unsupported": "A player's game does not fit this server, so no round can start.",
    "unknown_map": "The game does not have this map.",
    "missing_map": "The files of this map are missing on this machine.",
    "unknown_pilot": "This player has already left.",
}
# Answers to this program's own questions, which would only fill the log.
_ANSWERS = ("Player ", "Players Listed ", "Maps ")


class GameServerError(Exception):
    """The operator's wish cannot be fulfilled. The text says why."""


class Status:
    """What the server's own lines have told about it since its program started."""

    def __init__(self) -> None:
        self.is_up = False
        self.phase = "lobby"  # lobby, loading or round
        self.map_id = ""  # of the round being loaded or played
        self.next_map_id = ""
        self.player_count = 0
        self.players: dict[int, str] = {}
        self.away: set[int] = set()
        self.names: collections.OrderedDict[int, str] = collections.OrderedDict()
        self.timer_ends_at: float | None = None
        self.round_began_at: float | None = None
        self.last_result: dict | None = None
        self.refusal = ""
        self.refusal_count = 0
        self._listed: dict[int, str] = {}
        # One question for the players at a time: mw3server takes only a few commands at once,
        # and refuses more, which could then be one of the operator's.
        self._is_list_awaited = False
        self._is_list_outdated = False

    def read_line(self, line: str, now: float) -> list[str]:
        """Learns from a line, and returns the commands that ask for more."""
        words = line.split(" ")
        two_words = " ".join(words[:2])
        if words[0] == "Listening":
            self.is_up = True
            self._is_list_awaited = True
            return ["maps", "players"]
        if two_words == "Players Listed":
            self.players, self._listed = self._listed, {}
            self._is_list_awaited = self._is_list_outdated
            self._is_list_outdated = False
            return ["players"] if self._is_list_awaited else []
        elif words[0] == "Players":
            self.player_count = int(words[1].split("/")[0])
            self._is_list_outdated = self._is_list_awaited
            is_first_question = not self._is_list_awaited
            self._is_list_awaited = True
            return ["players"] if is_first_question else []
        elif words[0] == "Player":
            self._remember_player(int(words[1]), " ".join(words[2:]))
        elif two_words == "Lobby Timer":
            is_stopped = words[2] == "Stopped"
            self.timer_ends_at = None if is_stopped else now + int(words[2])
        elif two_words == "Next Map":
            self.next_map_id = words[2]
        elif two_words == "World Loading":
            self.phase, self.map_id, self.timer_ends_at = "loading", self.next_map_id, None
        elif two_words == "Round Active":
            self.phase, self.round_began_at = "round", now
        elif two_words == "Round Result":
            self._read_result(words)
        elif two_words in ("World Ended", "World Failed", "World Idle"):
            self.phase, self.map_id, self.round_began_at = "lobby", "", None
            self.away.clear()
        elif two_words == "Pilot Away":
            self.away.add(int(words[3]))
        elif two_words in ("Pilot Returned", "Pilot Left"):
            self.away.discard(int(words[3]))
        elif two_words == "World Rejected":
            self.refusal = REFUSALS.get(words[2], f"The server refused this: {words[2]}")
            self.refusal_count += 1
        return []

    def _remember_player(self, pilot_id: int, name: str) -> None:
        self._listed[pilot_id] = name
        self.names[pilot_id] = name
        self.names.move_to_end(pilot_id)
        while len(self.names) > MOST_REMEMBERED_NAMES:
            self.names.popitem(last=False)

    def _read_result(self, words: list[str]) -> None:
        # "Round Result 4 winner 7 7 5 0 9 2 1" or "Round Result 4 draw 7 5 0 9 5 1":
        # after the winner come pilot, kills and suicides of each.
        has_winner = words[3] == "winner"
        numbers = [int(word) for word in words[5 if has_winner else 4 :]]
        scores = [
            {"name": self.name_of(pilot_id), "kills": kills, "suicides": suicides}
            for pilot_id, kills, suicides in zip(
                numbers[0::3], numbers[1::3], numbers[2::3], strict=True
            )
        ]
        scores.sort(key=lambda score: (-score["kills"], score["suicides"]))
        winner = self.name_of(int(words[4])) if has_winner else ""
        self.last_result = {"winner": winner, "map": self.map_id, "scores": scores}

    def name_of(self, pilot_id: int) -> str:
        return self.names.get(pilot_id, f"Pilot {pilot_id}")


class GameServer:
    """Keeps one mw3server running for as long as the operator wants it to."""

    def __init__(self, server_id: str, folder: Path, program: Path) -> None:
        self.id = server_id
        self.folder = folder
        self.settings_path = folder / "server.toml"
        self.settings = server_settings.read(self.settings_path)
        self._program = program
        # Its presence says that the server is to run, also after the machine has restarted.
        self._wanted_path = folder / "wanted"
        # Its presence says that the server is to be in the public list (server_list.py).
        self._public_path = folder / "public"
        # Held for reading and changing everything below, never while waiting for the program.
        self._lock = threading.RLock()
        # Held for the whole of a start or a stop, so that two of them never mix.
        self._change_lock = threading.Lock()
        self._process: subprocess.Popen | None = None
        self._process_settings: dict | None = None
        self._status = Status()
        self._keeper: threading.Thread | None = None
        self._is_retired = False
        self._stop_wanted = threading.Event()
        self._problem = ""
        self._log: collections.deque[tuple[int, float, str]] = collections.deque(
            maxlen=MOST_LOG_LINES
        )
        self._log_count = 0

    @property
    def is_wanted(self) -> bool:
        return self._wanted_path.exists()

    @property
    def is_public(self) -> bool:
        return self._public_path.exists()

    def set_public(self, is_public: bool) -> None:
        """Counts at once, unlike the settings, and the game server knows nothing of it."""
        with self._change_lock:
            if self._is_retired:
                raise GameServerError("This server does not exist any more.")
            if is_public:
                self._public_path.touch()
            else:
                self._public_path.unlink(missing_ok=True)

    @property
    def is_on(self) -> bool:
        """Running, or about to be started again after a failure."""
        return self._keeper is not None and self._keeper.is_alive()

    def start(self) -> None:
        with self._change_lock:
            self._start()

    def stop(self, is_shutdown: bool = False) -> None:
        """Ends the server. At the shutdown of this program it stays wanted for the next time."""
        with self._change_lock:
            self._stop()
            if not is_shutdown:
                self._wanted_path.unlink(missing_ok=True)

    def restart(self) -> None:
        with self._change_lock:
            self._stop()
            self._start()

    def retire(self, new_folder: Path) -> None:
        """Moves the folder of a stopped server away. It can never be started again."""
        with self._change_lock:
            if self.is_on:
                raise GameServerError("Stop the server first.")
            self.folder.rename(new_folder)
            self._is_retired = True

    def _start(self) -> None:
        if self._is_retired:
            raise GameServerError("This server does not exist any more.")
        if self.is_on:
            return
        self._wanted_path.touch()
        self._stop_wanted.clear()
        self._problem = ""
        self._keeper = threading.Thread(target=self._keep_running, daemon=True)
        self._keeper.start()

    def _stop(self) -> None:
        self._stop_wanted.set()
        with self._lock:
            process = self._process
            if process is not None:
                _close_quietly(process.stdin)
        if process is not None:
            _wait_or_kill(process)
        if self._keeper is not None:
            self._keeper.join()
            self._keeper = None

    def send(self, command: str) -> None:
        with self._lock:
            if self._process is None or not self._status.is_up:
                raise GameServerError("The server is not running.")
            if not self._write(command):
                raise GameServerError("The server does not answer. Restart it.")

    def set_settings(self, settings: dict[str, dict]) -> None:
        with self._lock:
            self.settings = settings

    def ports(self) -> set[int]:
        """Its port, and the one it still has until its next start if that was changed."""
        with self._lock:
            used = [self.settings, self._process_settings or self.settings]
            return {settings["server"]["port"] for settings in used}

    def describe(self) -> dict:
        """Everything the page shows about the server."""
        now = time.monotonic()
        with self._lock:
            status = self._status
            if not self.is_on:
                state = "stopped"
            elif self._problem:
                state = "failed"
            else:
                state = "running" if status.is_up else "starting"
            used_settings = self._process_settings or self.settings
            players = [
                {"id": pilot_id, "name": name, "away": False}
                for pilot_id, name in status.players.items()
            ]
            players += [
                {"id": pilot_id, "name": status.name_of(pilot_id), "away": True}
                for pilot_id in status.away
                if pilot_id not in status.players
            ]
            has_new_settings = self._process is not None and self._process_settings != self.settings
            return {
                "id": self.id,
                "name": used_settings["server"]["name"],
                "port": used_settings["server"]["port"],
                "max_players": used_settings["server"]["max_players"],
                "state": state,
                "problem": self._problem,
                "phase": status.phase,
                "map": status.map_id,
                "next_map": status.next_map_id,
                "player_count": status.player_count,
                "players": players,
                "timer_left": _seconds_until(status.timer_ends_at, now),
                "time_left": self._round_time_left(now),
                "last_result": status.last_result,
                "refusal": status.refusal,
                "refusal_count": status.refusal_count,
                "has_new_settings": has_new_settings,
                "is_public": self.is_public,
            }

    def log_after(self, count: int) -> dict:
        with self._lock:
            lines = [
                {"time": written_at, "text": text}
                for number, written_at, text in self._log
                if number > count
            ]
            return {"lines": lines, "count": self._log_count}

    def _round_time_left(self, now: float) -> int | None:
        if self._status.round_began_at is None or self._process_settings is None:
            return None
        minutes = self._process_settings["rules"]["time_limit_minutes"]
        if minutes == "unlimited":
            return None
        return _seconds_until(self._status.round_began_at + minutes * 60, now)

    def _keep_running(self) -> None:
        retry_s = FIRST_RETRY_S
        while not self._stop_wanted.is_set():
            started_at = time.monotonic()
            problem = self._run_once()
            if self._stop_wanted.is_set():
                break
            if time.monotonic() - started_at >= STEADY_AFTER_S:
                retry_s = FIRST_RETRY_S
            with self._lock:
                self._problem = problem
            self._add_log(f"{problem} Trying again in {retry_s} seconds.")
            self._stop_wanted.wait(retry_s)
            retry_s = min(retry_s * 2, LONGEST_RETRY_S)
        self._add_log("Stopped.")

    def _run_once(self) -> str:
        """Runs the program until it ends, and returns what went wrong."""
        with self._lock:
            # Otherwise a stop() just before would have found no program to end.
            if self._stop_wanted.is_set():
                return ""
            try:
                process = subprocess.Popen(
                    [str(self._program), "--config", str(self.settings_path)],
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    bufsize=0,
                )
            except OSError as error:
                return f"The server's program could not be started: {error}."
            # A program that hangs must not hold up this one: see _write().
            os.set_blocking(process.stdin.fileno(), False)
            self._process = process
            self._process_settings = self.settings
            self._status = Status()
        last_line = ""
        output = io.BufferedReader(process.stdout)
        try:
            while raw_line := output.readline(MOST_LINE_BYTES):
                last_line = raw_line.decode("utf-8", "replace").rstrip("\r\n")
                self._take_line(last_line)
        finally:
            _close_quietly(process.stdin)
            exit_code = process.wait()
            output.close()
            with self._lock:
                self._process = None
                self._process_settings = None
                self._status = Status()
        return f"The server ended by itself (code {exit_code}, last line: {last_line!r})."

    def _take_line(self, line: str) -> None:
        with self._lock:
            try:
                questions = self._status.read_line(line, time.monotonic())
            except (ValueError, IndexError):
                # Not one of the lines known here. It is in the log all the same.
                questions = []
            if self._status.is_up:
                self._problem = ""
            if line.startswith("Listening "):
                self._note_used_settings()
            for question in questions:
                self._write(question)
        if not line.startswith(_ANSWERS):
            self._add_log(line)

    def _note_used_settings(self) -> None:
        """What the program has read, should the file have changed just while it started."""
        try:
            self._process_settings = server_settings.read(self.settings_path)
        except server_settings.SettingsError:
            pass  # Then self.settings, taken before, is as good as anything.

    def _write(self, command: str) -> bool:
        """False if the program takes no more commands, because it hangs or is ending."""
        line = command.encode("ascii") + b"\n"
        try:
            # Far less than a pipe takes in one piece, so never only a part of the line.
            return self._process.stdin.write(line) == len(line)
        except (OSError, ValueError):
            return False

    def _add_log(self, text: str) -> None:
        with self._lock:
            self._log_count += 1
            self._log.append((self._log_count, time.time(), text))
        # For the journal of the machine, which keeps more than the page shows.
        try:
            print(f"[{self.id}] {text}", flush=True)
        except OSError:
            pass  # Without a journal the game goes on all the same.


def _seconds_until(moment: float | None, now: float) -> int | None:
    return None if moment is None else max(0, round(moment - now))


def _close_quietly(pipe) -> None:
    try:
        pipe.close()
    except OSError:
        pass  # The program at the other end is already gone.


def _wait_or_kill(process: subprocess.Popen) -> None:
    try:
        process.wait(STOP_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
