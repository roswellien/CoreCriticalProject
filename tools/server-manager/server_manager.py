"""Runs the MechWarrior 3 game servers of this machine, with a page to control them.

  python3 server_manager.py run machine.toml           runs until it is told to stop
  python3 server_manager.py set-password machine.toml  asks for the page's password

README.md beside this file says how to install it.
"""

from __future__ import annotations

import getpass
import signal
import sys
import threading
from pathlib import Path

from machine import ConfigError, Machine, MachineConfig, read_config
from passwords import PasswordFile
from server_list import ServerList
from web import ControlServer


def _password_file(config: MachineConfig) -> PasswordFile:
    return PasswordFile(config.data_dir / "password.json")


def set_password(config: MachineConfig) -> int:
    config.data_dir.mkdir(parents=True, exist_ok=True)
    password = getpass.getpass("New password for the control page: ")
    if getpass.getpass("The same again: ") != password:
        print("The two are not the same. Nothing was changed.", file=sys.stderr)
        return 1
    try:
        _password_file(config).set(password)
    except ValueError as error:
        print(f"{error} Nothing was changed.", file=sys.stderr)
        return 1
    print("The password is set. Whoever was signed in has to sign in again.")
    return 0


def run(config: MachineConfig) -> int:
    if not config.program.is_file():
        print(f"{config.program} is missing", file=sys.stderr)
        return 1
    machine = Machine(config)
    server_list = ServerList(machine, config.server_list_url)
    password_file = _password_file(config)
    try:
        # Before any game server starts: if this program already runs, this fails.
        page = ControlServer(machine, password_file, server_list)
    except OSError as error:
        print(f"Cannot listen on {config.address}:{config.port}: {error}", file=sys.stderr)
        return 1

    def stop(_signal_number, _frame) -> None:
        # shutdown() waits for serve_forever(), which this signal has interrupted.
        threading.Thread(target=page.shutdown, daemon=True).start()

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    machine.start_wanted()
    server_list.start()
    print(f"The control page is http://{config.address}:{config.port}/", flush=True)
    if not password_file.version():
        print("It has no password yet, so nobody can sign in. Use set-password.", flush=True)
    try:
        page.serve_forever()
    finally:
        try:
            page.server_close()
            server_list.stop()
        finally:
            machine.stop_all()
    return 0


def main(arguments: list[str]) -> int:
    commands = {"run": run, "set-password": set_password}
    if len(arguments) != 2 or arguments[0] not in commands:
        print(__doc__, file=sys.stderr)
        return 2
    # A character that the journal cannot show must not stop a game server.
    sys.stdout.reconfigure(errors="backslashreplace")
    try:
        config = read_config(Path(arguments[1]).resolve())
    except ConfigError as error:
        print(error, file=sys.stderr)
        return 1
    return commands[arguments[0]](config)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
