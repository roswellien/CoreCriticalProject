"""What the game offers a server to choose from, as the page shows it.

The names must be the ones that mw3server takes in its settings file. Its own lists are in
runtime/mw3-re: docs/dedicated-server.example.toml, src/mech3/dedicated_maps.h and
src/server/stock_variants.cpp. test_server_manager.py compares
them with a real mw3server if it gets one.
"""

from __future__ import annotations

MAPS = [
    {"id": "c1mp1", "name": "Beachhead", "size": "Medium", "players": 8},
    {"id": "c1mp2", "name": "River Valley", "size": "Medium", "players": 8},
    {"id": "c2mp1", "name": "Lake Bed", "size": "Medium", "players": 8},
    {"id": "c2mp2", "name": "The Villa", "size": "Medium", "players": 8},
    {"id": "c3mp1", "name": "Dropship", "size": "Large", "players": 16},
    {"id": "c3mp2", "name": "Pyramids", "size": "Medium", "players": 8},
    {"id": "c3mp3", "name": "Durgan City", "size": "Medium", "players": 8},
    {"id": "c3mp4", "name": "Spaceport", "size": "Large", "players": 16},
    {"id": "c4mp1", "name": "Train Station", "size": "Large", "players": 16},
    {"id": "c4mp2", "name": "The Gorge", "size": "XL", "players": 24},
]
MAP_IDS = {game_map["id"] for game_map in MAPS}

# Name, tons, and how many alternates there are besides "Primary".
_CHASSIS = [
    ("Annihilator", 100, 0),
    ("Avatar", 70, 3),
    ("Blackhawk", 50, 4),
    ("Bushwacker", 55, 0),
    ("Cauldron Born", 65, 3),
    ("Champion", 60, 0),
    ("Daishi", 100, 2),
    ("Firefly", 30, 0),
    ("Madcat", 75, 4),
    ("Orion", 75, 0),
    ("Owens", 35, 4),
    ("Puma", 35, 4),
    ("Shadowcat", 45, 2),
    ("Strider", 40, 4),
    ("Sunder", 90, 2),
    ("Supernova", 90, 0),
    ("Thor", 70, 4),
    ("Vulture", 60, 3),
]


def _variants(chassis: str, alternates: int) -> list[str]:
    letters = "ABCD"[:alternates]
    return [f"{chassis}: Primary"] + [f"{chassis}: Alternate {letter}" for letter in letters]


MECHS = [
    {"name": name, "tons": tons, "variants": _variants(name, alternates)}
    for name, tons, alternates in _CHASSIS
]
VARIANTS = {variant for mech in MECHS for variant in mech["variants"]}
