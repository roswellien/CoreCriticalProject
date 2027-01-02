"""All game servers of this machine, and the file that describes the machine."""

from __future__ import annotations

import dataclasses
import ipaddress
import re
import secrets
import threading
import time
import tomllib
import urllib.parse
from pathlib import Path

import server_settings
from game_server import GameServer, GameServerError

DEFAULT_PAGE_PORT = 27980
_SERVER_ID = re.compile(r"[a-z0-9][a-z0-9-]{0,31}")


class ConfigError(ValueError):
    """The machine's file cannot be used. The text says why."""


@dataclasses.dataclass(frozen=True)
class MachineConfig:
    """Set by whoever installs this program. The page shows some of it and changes none."""

    title: str
    address: str  # of the page and of the game servers
    allowed_network: ipaddress.IPv4Network  # whoever is outside gets no answer
    program: Path
    game_dir: str
    data_dir: Path
    # Each game server listens on one of these. Which of them players can reach from outside,
    # and how, is up to the firewall and the router.
    game_ports: tuple[int, ...]
    port: int = DEFAULT_PAGE_PORT
    host_names: tuple[str, ...] = ()  # by which a browser may call the page, besides the address
    # Where servers are reported whose operator wants them in the public list.
    server_list_url: str = "https://corecritical.dev/api/servers"
    links: tuple[dict, ...] = ()  # to the pages of other machines: name and url


def read_config(path: Path) -> MachineConfig:
    try:
        content = tomllib.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise ConfigError(f"Cannot read {path}: {error}") from error
    known = {field.name for field in dataclasses.fields(MachineConfig)}
    unknown = set(content) - known
    if unknown:
        raise ConfigError(f"{path}: unknown setting {min(unknown)}")
    try:
        content["address"] = str(ipaddress.IPv4Address(content["address"]))
        content["allowed_network"] = ipaddress.IPv4Network(content["allowed_network"])
        # Relative folders are beside the file, wherever the program was started.
        for key in ("program", "data_dir", "game_dir"):
            content[key] = (path.parent / content[key]).resolve()
        content["game_dir"] = str(content["game_dir"])
        content["game_ports"] = tuple(content["game_ports"])
        content["host_names"] = tuple(name.lower() for name in content.get("host_names", []))
        content["links"] = tuple(
            {"name": str(link["name"]), "url": str(link["url"])}
            for link in content.get("links", [])
        )
        config = MachineConfig(**content)
    except (KeyError, TypeError, ValueError, AttributeError) as error:
        raise ConfigError(f"{path}: missing or wrong setting: {error}") from error
    _check_config(path, config)
    return config


def _check_config(path: Path, config: MachineConfig) -> None:
    if config.allowed_network.prefixlen == 0:
        # There is no HTTPS, so the password would cross the internet in plain text.
        raise ConfigError(f"{path}: allowed_network must not be the whole internet")
    ports = (config.port, *config.game_ports)
    if not config.game_ports or not all(type(port) is int and 0 < port < 65536 for port in ports):
        raise ConfigError(f"{path}: port and game_ports must be numbers from 1 to 65535")
    if len(set(config.game_ports)) != len(config.game_ports):
        raise ConfigError(f"{path}: game_ports has one port twice")
    if not _is_safe_list_url(config.server_list_url):
        raise ConfigError(f"{path}: server_list_url must be an address that starts with https://")
    if not all(link["url"].startswith(("http://", "https://")) for link in config.links):
        raise ConfigError(f"{path}: the url of a link must start with http://")


def _is_safe_list_url(url: object) -> bool:
    """The reports carry a secret, so they go unencrypted only within this machine, for tests."""
    try:
        parts = urllib.parse.urlsplit(str(url))
        _ = parts.port  # Raises if it is no number.
    except ValueError:
        return False
    is_here = parts.scheme == "http" and parts.hostname in ("127.0.0.1", "localhost")
    return bool(parts.hostname) and (parts.scheme == "https" or is_here)


class Machine:
    """Creates, changes and removes the game servers. Each has a folder in data_dir/servers."""

    def __init__(self, config: MachineConfig) -> None:
        self.config = config
        self._servers_dir = config.data_dir / "servers"
        self._servers_dir.mkdir(parents=True, exist_ok=True)
        # Held while the list of servers or a server's port changes.
        self._lock = threading.Lock()
        self._servers: dict[str, GameServer] = {}
        for folder in sorted(self._servers_dir.iterdir()):
            if _SERVER_ID.fullmatch(folder.name) and (folder / "server.toml").is_file():
                self._load(folder)

    def _load(self, folder: Path) -> None:
        try:
            self._servers[folder.name] = GameServer(folder.name, folder, self.config.program)
        except server_settings.SettingsError as error:
            # The others can run all the same.
            print(f"[{folder.name}] left out: {error}", flush=True)

    def start_wanted(self) -> None:
        for server in self._servers.values():
            if server.is_wanted:
                server.start()

    def stop_all(self) -> None:
        with self._lock:
            stoppers = [
                threading.Thread(target=server.stop, kwargs={"is_shutdown": True})
                for server in self._servers.values()
            ]
            for stopper in stoppers:
                stopper.start()
            for stopper in stoppers:
                stopper.join()

    def servers(self) -> list[GameServer]:
        with self._lock:
            return sorted(
                self._servers.values(), key=lambda server: server.settings["server"]["port"]
            )

    def server(self, server_id: str) -> GameServer:
        with self._lock:
            if server_id not in self._servers:
                raise GameServerError("This server does not exist any more.")
            return self._servers[server_id]

    def create(self) -> GameServer:
        """A new server with the game's usual settings on the first free port. It does not run yet."""
        with self._lock:
            used_ports = self._used_ports()
            free_ports = [port for port in self.config.game_ports if port not in used_ports]
            if not free_ports:
                raise GameServerError("All ports for game servers on this machine are in use.")
            settings = server_settings.merge({})
            settings["server"]["port"] = free_ports[0]
            settings["server"]["name"] = f"{self.config.title} {len(self._servers) + 1}"
            server_id = f"server-{secrets.token_hex(4)}"
            folder = self._servers_dir / server_id
            folder.mkdir()
            try:
                self._write(folder / "server.toml", settings)
                server = GameServer(server_id, folder, self.config.program)
            except BaseException:
                folder.rmdir()
                raise
            self._servers[server_id] = server
            return server

    def change_settings(self, server_id: str, given: object, before: object = None) -> None:
        """Stores new settings. A running server takes them when it is started again.

        `before` is what the sender changed them from, if known: somebody else may have stored
        others since, which must not be lost without a word.
        """
        server = self.server(server_id)
        settings = server_settings.merge(given)
        port = settings["server"]["port"]
        with self._lock:
            # It can have been removed in the meantime.
            if self._servers.get(server_id) is not server:
                raise GameServerError("This server does not exist any more.")
            if before is not None and before != server.settings:
                raise GameServerError("Somebody else has changed them. Open the settings again.")
            if port not in self.config.game_ports:
                raise server_settings.SettingsError(
                    f"Port {port} is not for game servers on this machine"
                )
            if port in self._used_ports(except_for=server_id):
                raise server_settings.SettingsError(f"Another server already has port {port}")
            self._write(server.settings_path, settings)
            server.set_settings(settings)

    def remove(self, server_id: str) -> None:
        """Takes a stopped server out. Its folder is kept in data_dir/removed."""
        with self._lock:
            server = self._servers.get(server_id)
            if server is None:
                raise GameServerError("This server does not exist any more.")
            removed_dir = self.config.data_dir / "removed"
            removed_dir.mkdir(exist_ok=True)
            server.retire(removed_dir / f"{server_id}-{time.time_ns()}")
            del self._servers[server_id]

    def _write(self, path: Path, settings: dict[str, dict]) -> None:
        text = server_settings.to_toml(settings, self.config.address, self.config.game_dir)
        server_settings.write(path, text, self.config.program)

    def _used_ports(self, except_for: str = "") -> set[int]:
        others = [server for server in self._servers.values() if server.id != except_for]
        return set().union(*(server.ports() for server in others))
