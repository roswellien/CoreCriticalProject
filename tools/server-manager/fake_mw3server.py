"""Stands in for mw3server in the tests: the same lines and commands, without a game.

The name in the settings tells it to misbehave: "crash" ends it at once, "stuck" ignores the
end of its input, and "deaf" reads none of it. Commands that only exist here: "join ID NAME" and "print TEXT".
"""

import socket
import struct
import sys
import threading
import time
import tomllib


def say(line: str) -> None:
    sys.stdout.buffer.write(line.encode("utf-8") + b"\n")
    sys.stdout.buffer.flush()


def answer_searches(settings: dict, players: dict) -> None:
    """Like net_enet.cpp: who asks with 128 bytes learns what the server is."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as answerer:
        try:
            answerer.bind((settings["address"], settings["port"]))
        except OSError:
            return  # Most tests do not need it, and the port can be in use on this computer.
        while True:
            try:
                question, asker = answerer.recvfrom(2048)
            except ConnectionResetError:
                continue  # Windows tells this way that an asker did not wait.
            if len(question) < 128 or not question.startswith(b"MW3R?"):
                continue
            name = settings["name"].encode("utf-8")[:63]
            answer = b"MW3R!" + struct.pack("<IHI", 2, settings["port"], len(name)) + name
            answer += struct.pack("<6I", len(players), settings["max_players"], 0, 40, 0, 0)
            answerer.sendto(answer, asker)


def main() -> int:
    with open(sys.argv[2], "rb") as file:
        settings = tomllib.load(file)["server"]
    if sys.argv[1] == "--check-config":
        if 2 <= settings["max_players"] <= 8:
            say("Settings OK")
            return 0
        print(f"{sys.argv[2]}: line 5: max_players must be from 2 to 8", file=sys.stderr)
        return 1
    if settings["name"] == "crash":
        print("Failed to bind", file=sys.stderr)
        return 1
    say(f"Listening {settings['address']}:{settings['port']} 0/{settings['max_players']}")
    say("Next Map c1mp1")
    while settings["name"] == "deaf":
        time.sleep(1)
    players: dict[str, str] = {}
    threading.Thread(target=answer_searches, args=(settings, players), daemon=True).start()
    for raw_line in sys.stdin.buffer:
        words = raw_line.decode().strip().split(" ", 2)
        if words[0] == "players":
            for pilot_id, name in players.items():
                say(f"Player {pilot_id} {name}")
            say(f"Players Listed {len(players)}")
        elif words[0] == "maps":
            say("Maps sequential c1mp1 c1mp2")
            say("Next Map c1mp1")
        elif words[0] == "map":
            say(f"Next Map {words[1]}")
        elif words[0] == "join":
            players[words[1]] = words[2]
            say(f"Players {len(players)}/{settings['max_players']}")
        elif words[0] == "kick" and words[1] in players:
            del players[words[1]]
            say(f"Pilot Dropped {words[1]} operator")
            say(f"Players {len(players)}/{settings['max_players']}")
        elif words[0] == "kick":
            say("World Rejected unknown_pilot")
        elif words[0] == "print":
            say(raw_line.decode().strip().removeprefix("print "))
        else:
            say("World Rejected invalid_command")
    while settings["name"] == "stuck":
        time.sleep(1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
