"""The lighting presets of earlier versions, to find them in saved maps.

A map saved with a preset holds its numbers, not its name, so an editor compares the numbers.
`old_lighting.json` keeps them as plain data, one entry for each earlier version:

1. Dusk and night were nearly black on the ground, and the brightness of surfaces the sun doesn't
   light was the wrong way round.
2. The ground was light enough, but every sky had a sunset's orange haze and was black opposite
   the sun.

Never correct that file: it must keep the old numbers, mistakes included.
"""

from __future__ import annotations

import json
from functools import lru_cache
from pathlib import Path
from typing import Any

from .environment import EnvironmentConfig, get_environment_preset, solve_time_of_day

# The presets an editor offers, by the names it shows.
PRESET_TITLES = (
    ("dawn", "Dawn"),
    ("morning", "Morning"),
    ("noon", "Noon"),
    ("afternoon", "Afternoon"),
    ("sunset", "Sunset"),
    ("dusk", "Dusk"),
    ("night", "Night"),
    ("pitch_black", "Very dark night"),
    ("storm", "Thunderstorm"),
    ("dust", "Dust storm"),
    ("smog", "Smog"),
    ("volcanic", "Volcanic"),
)
# Still read from old files, but not offered: every base is an outdoor world, and an indoor map
# has neither sky nor sun.
RETIRED_PRESET_TITLES = (("interior", "Indoors"),)

# The saved numbers are those for c1, c2 and t1. On these bases compass north is the other way, so
# the sun's direction differs by half a turn.
TURNED_BASES = ("c3", "c4", "c4b")
# These two have no time of day, so their direction is the same on every base.
WITHOUT_DIRECTION = ("default", "interior")


@lru_cache(maxsize=1)
def _old_versions() -> list[dict[str, Any]]:
    return json.loads(Path(__file__).with_name("old_lighting.json").read_text(encoding="utf-8"))


def _values(environment: EnvironmentConfig) -> dict[str, Any]:
    """What a preset sets. Placed lights belong to the map, so a preset leaves them."""
    values = environment.to_dict()
    del values["env_lights"]
    return values


def _light(values: dict[str, Any]) -> str:
    """The values without the preset's name, which doesn't change the light, to compare by."""
    return repr(sorted((name, value) for name, value in values.items() if name != "preset_name"))


def _todays(name: str, base_world: str) -> EnvironmentConfig:
    """Today's lighting for an entry of the file: a preset, a time such as "20:15", or "default"."""
    if name == "default":
        return EnvironmentConfig()
    if ":" in name:
        hour, minute = name.split(":")
        return solve_time_of_day(int(hour) + int(minute) / 60.0, base_world=base_world)
    return get_environment_preset(name, base_world)


def replaced_lighting(base_world: str) -> list[dict[str, Any]]:
    """Every old preset and time of day whose values changed, with the values it has now.

    Each entry has a `title` to show, the `old` values to look for and the `new` ones. All old
    values differ from each other, and no new ones equal another entry's old ones.
    """
    titles = dict(PRESET_TITLES + RETIRED_PRESET_TITLES)
    titles["default"] = "the default lighting"
    entries = []
    seen = set()
    for version in _old_versions():
        # The presets come first in the file: where a time of day had the same numbers, the
        # preset's name is the one to show.
        for name, changes in [*version["presets"].items(), ("default", {})]:
            old = {**version["default"], **changes}
            if base_world in TURNED_BASES and name not in WITHOUT_DIRECTION:
                old["azimuth"] = round((old["azimuth"] + 180.0) % 360.0, 3)
            new = _values(_todays(name, base_world))
            light = _light(old)
            if light in seen or light == _light(new):
                continue
            seen.add(light)
            title = titles.get(name, f"the time {name}")
            entries.append({"title": title, "old": old, "new": new})
    return entries
