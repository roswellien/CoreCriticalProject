"""Reads and writes a game server's settings file (server.toml).

The page sends settings as plain values. This module only lets known settings of the right
type through and turns them into a file. Whether the values make sense, mw3server itself
decides with --check-config, so that the rules are in one place only.
"""

from __future__ import annotations

import os
import subprocess
import tomllib
from pathlib import Path

from catalogue import MAP_IDS, VARIANTS

CHECK_TIMEOUT_S = 20


class SettingsError(ValueError):
    """The settings cannot be used. The text is for the operator."""


# The values that mw3server takes when the file does not have a setting.
DEFAULTS: dict[str, dict] = {
    "server": {"port": 27930, "name": "MW3 Server", "max_players": 8},
    "start": {
        "automatic": True,
        "min_players": 2,
        "timer_seconds": 60,
        "ready_seconds": 5,
        "load_stall_seconds": 30,
        "load_limit_minutes": 5,
        "late_join": "immediate",
    },
    "rules": {"kill_limit": 5, "time_limit_minutes": 10, "respawn": True},
    "mechs": {"max_tons": 100, "custom_variants": True, "stock_variants": "all"},
    "maps": {"rotation": "all", "order": "sequential", "fit_players": False},
}
# These can also be the text "unlimited".
_LIMITS = {"kill_limit", "time_limit_minutes"}
# These are "all", or a list of names from the game.
_LISTS = {"stock_variants": VARIANTS, "rotation": MAP_IDS}
_MOST_LIST_ITEMS = 100


def _checked_list(key: str, value: object) -> object:
    if value == "all":
        return value
    is_list = isinstance(value, list) and 0 < len(value) <= _MOST_LIST_ITEMS
    if not is_list or not all(isinstance(item, str) for item in value):
        raise SettingsError(f"{key}: choose at least one")
    unknown = [item for item in value if item not in _LISTS[key]]
    if unknown:
        raise SettingsError(f"{key}: the game does not have {unknown[0]!r}")
    return value


def _checked_value(key: str, value: object, default: object) -> object:
    if key in _LISTS:
        return _checked_list(key, value)
    if key in _LIMITS and value == "unlimited":
        return value
    # type() and not isinstance(): for Python, True is a whole number too.
    if type(value) is not type(default):
        raise SettingsError(f"{key}: this is not a value for it")
    return value


def merge(given: object) -> dict[str, dict]:
    """The given settings, with the default where one is missing. Refuses unknown ones."""
    if not isinstance(given, dict):
        raise SettingsError("These are no settings")
    unknown_sections = set(given) - set(DEFAULTS)
    if unknown_sections:
        raise SettingsError(f"Unknown settings: {min(map(str, unknown_sections))}")
    merged = {}
    for section, defaults in DEFAULTS.items():
        values = given.get(section, {})
        if not isinstance(values, dict):
            raise SettingsError(f"{section}: these are no settings")
        unknown = set(values) - set(defaults)
        if unknown:
            raise SettingsError(f"Unknown setting: {min(map(str, unknown))}")
        merged[section] = {
            key: _checked_value(key, values.get(key, default), default)
            for key, default in defaults.items()
        }
    return merged


def _toml_text(text: str) -> str:
    escaped = []
    for char in text:
        is_control = ord(char) < 0x20 or ord(char) == 0x7F
        if char in '"\\':
            escaped.append("\\" + char)
        elif is_control:
            escaped.append(f"\\u{ord(char):04x}")
        else:
            escaped.append(char)
    return '"' + "".join(escaped) + '"'


def _toml_value(value: object) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, list):
        return "[" + ", ".join(_toml_text(item) for item in value) + "]"
    return _toml_text(str(value))


def to_toml(settings: dict[str, dict], address: str, game_dir: str) -> str:
    """The text of the settings file. Address and folder belong to the machine, not the page."""
    lines = ["# Written by the control page (tools/server-manager), which replaces this file."]
    for section, values in settings.items():
        lines += ["", f"[{section}]"]
        if section == "server":
            lines += [f"address = {_toml_text(address)}", f"game_dir = {_toml_text(game_dir)}"]
        lines += [f"{key} = {_toml_value(value)}" for key, value in values.items()]
    return "\n".join(lines) + "\n"


def _spelled_like_the_game(names: object) -> object:
    """mw3server takes "Mad Cat: Primary" for "Madcat: Primary". The page knows one spelling."""
    if not isinstance(names, list):
        return names
    known = {variant.replace(" ", "").lower(): variant for variant in VARIANTS}
    return [known.get(str(name).replace(" ", "").lower(), name) for name in names]


def read(path: Path) -> dict[str, dict]:
    """The settings in a file, also in one that was written by hand."""
    try:
        content = tomllib.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as error:
        raise SettingsError(f"Cannot read {path.name}: {error}") from error
    not_for_the_page = {"server": ("address", "game_dir"), "rules": ("game_type",)}
    for section, keys in not_for_the_page.items():
        if isinstance(content.get(section), dict):
            for key in keys:
                content[section].pop(key, None)
    mechs = content.get("mechs")
    if isinstance(mechs, dict) and "stock_variants" in mechs:
        mechs["stock_variants"] = _spelled_like_the_game(mechs["stock_variants"])
    return merge(content)


def check_file(program: Path, path: Path) -> None:
    """Lets mw3server look at the file. Raises with its reason if it would not start with it."""
    try:
        result = subprocess.run(
            [str(program), "--check-config", str(path)],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=CHECK_TIMEOUT_S,
            check=False,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        raise SettingsError(f"mw3server could not check the settings: {error}") from error
    if result.returncode != 0:
        reason = (result.stderr or result.stdout).strip() or f"exit code {result.returncode}"
        # The operator of the page knows no files, only the setting that is wrong.
        raise SettingsError(reason.removeprefix(f"Invalid settings file {path}: "))


def write(path: Path, text: str, program: Path) -> None:
    """Replaces the file if mw3server accepts the new one. The old one stays as server.toml.bak."""
    new_path = path.with_suffix(".new")
    try:
        try:
            new_path.write_text(text, encoding="utf-8", newline="\n")
        except UnicodeEncodeError as error:
            raise SettingsError("The name has characters that cannot be stored") from error
        check_file(program, new_path)
        if path.exists():
            path.with_suffix(".toml.bak").write_bytes(path.read_bytes())
        os.replace(new_path, path)
    finally:
        new_path.unlink(missing_ok=True)
