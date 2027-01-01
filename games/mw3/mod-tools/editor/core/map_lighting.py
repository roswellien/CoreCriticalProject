"""Describe a map's lighting settings to an editor: their limits, defaults and presets.

An editor gets everything from here, so that it has no second copy of the formulas and limits in
environment.py.
"""

from __future__ import annotations

from typing import Any

from .environment import ENV_FIELDS, EnvironmentConfig, get_environment_preset, solve_time_of_day
from .map_export import LIGHTING_GROUPS
from .old_lighting import replaced_lighting

# The names the browser editor uses, in the order an editor should show them.
PRESETS = (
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
    ("interior", "Indoors"),
)

# An editor's time slider moves in quarters of an hour.
STEPS_PER_HOUR = 4


def _values(environment: EnvironmentConfig) -> dict[str, Any]:
    """Return what a preset sets. Placed lights belong to the map, so a preset leaves them."""
    values = environment.to_dict()
    del values["env_lights"]
    return values


def describe_lighting(base_world: str = "c1") -> dict[str, Any]:
    """Return the fields with their limits and groups, the defaults, presets and day, and what
    earlier versions set instead (`replaced`, and `old_defaults` for a field that isn't saved).

    Presets and the day depend on the base, because compass north isn't the same in each world.
    """
    group_of = {name: group for group, names in LIGHTING_GROUPS.items() for name in names}
    replaced = replaced_lighting(base_world)
    old_defaults = next(
        entry["old"] for entry in replaced if entry["title"] == "the default lighting"
    )
    return {
        "fields": [
            {
                "name": name,
                # Zero in ENV_FIELDS means a switch, which has no number of its own.
                "count": count,
                "least": least,
                "most": most,
                "group": group_of.get(name),
            }
            for name, count, least, most in ENV_FIELDS
        ],
        "defaults": _values(EnvironmentConfig()),
        "old_defaults": old_defaults,
        "replaced": replaced,
        "presets": [
            {
                "id": name,
                "title": title,
                "values": _values(get_environment_preset(name, base_world)),
            }
            for name, title in PRESETS
        ],
        "day": [
            _values(solve_time_of_day(step / STEPS_PER_HOUR, base_world=base_world))
            for step in range(24 * STEPS_PER_HOUR)
        ],
    }
