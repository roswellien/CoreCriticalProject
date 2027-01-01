"""The lighting presets as they were before they got playable values, to find them in saved maps.

The old dusk, night and darkest night were nearly black on the ground, and the brightness of
surfaces the sun doesn't light was the wrong way round: full at night, none by day. A map saved
with one of them holds its numbers, not its name, so an editor compares the numbers.

Everything between the two marks below is frozen. It must keep giving the old numbers, mistakes
included, so never correct it together with environment.py.
"""

from __future__ import annotations

import math
from typing import Any

from .environment import EnvironmentConfig, get_environment_preset, solve_time_of_day

# The presets by the names an editor shows, with the day's own ones first: where a time of day
# and a preset had the same numbers, the preset's name is the one to show.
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
    ("interior", "Indoors"),
)
# An editor's time slider moved in quarters of an hour.
STEPS_PER_HOUR = 4


# --- Frozen: the old values ---


def _old_default(**changes: Any) -> EnvironmentConfig:
    return EnvironmentConfig(night_world_gain=0.0, **changes)


def _old_time_of_day(
    hour: float, base_azimuth: float = 180.0, base_world: str = "c1"
) -> EnvironmentConfig:
    h = hour % 24.0

    # Solar calculation:
    # 06:00 is sunrise (elevation 0 deg, east azimuth 90)
    # 12:00 is solar noon (elevation 75 deg, south azimuth 180)
    # 18:00 is sunset (elevation 0 deg, west azimuth 270)
    # 00:00 is midnight (elevation -60 deg, north azimuth 0)
    sun_progress = (h - 6.0) / 12.0  # 0.0 at dawn, 0.5 at noon, 1.0 at dusk

    if 0.0 <= sun_progress <= 1.0:
        # Daytime solar arc
        el = math.sin(sun_progress * math.pi) * 75.0
        az = 90.0 + sun_progress * 180.0
    else:
        # Nighttime moon position
        night_progress = (h - 18.0) % 24.0 / 12.0
        el = math.sin(night_progress * math.pi) * 35.0  # Moon reaches 35 deg
        az = (270.0 + night_progress * 180.0) % 360.0

    # Ours (#1019): the compass reverses with the base world's map scale (mpp).
    if base_world not in ("c1", "c2", "c3", "c4", "c4b", "t1"):
        raise ValueError(f"Unknown lighting base world: {base_world}")
    offset = 270.0 if base_world in ("c3", "c4", "c4b") else 90.0
    cfg = _old_default(time_of_day=h, azimuth=(az + offset) % 360.0,
                       elevation=max(1.0, el))

    if 5.0 <= h < 7.0:
        # Dawn / Twilight
        t = (h - 5.0) / 2.0
        cfg.preset_name = "dawn"
        cfg.sun_strength = 0.4 + t * 0.4
        cfg.sun_color = [1.0, 0.55 + t * 0.25, 0.3 + t * 0.3]
        cfg.ambient_strength = 0.15 + t * 0.10
        cfg.ambient_color = [0.45, 0.35, 0.60]
        cfg.sky_tint = [0.40, 0.30, 0.55]
        cfg.sky_glow_color = [1.0, 0.45, 0.20]
        cfg.fog_distance = 1100.0
    elif 7.0 <= h < 11.0:
        # Morning
        cfg.preset_name = "morning"
        cfg.sun_strength = 0.95
        cfg.sun_color = [1.0, 0.92, 0.80]
        cfg.ambient_strength = 0.28
        cfg.ambient_color = [0.40, 0.50, 0.65]
        cfg.sky_tint = [0.42, 0.62, 0.90]
        cfg.fog_distance = 1800.0
    elif 11.0 <= h < 15.0:
        # High Noon
        cfg.preset_name = "noon"
        cfg.sun_strength = 1.15
        cfg.sun_color = [1.0, 1.0, 0.95]
        cfg.ambient_strength = 0.35
        cfg.ambient_color = [0.45, 0.55, 0.70]
        cfg.sky_tint = [0.45, 0.65, 0.95]
        cfg.fog_distance = 2500.0
    elif 15.0 <= h < 17.5:
        # Afternoon
        cfg.preset_name = "afternoon"
        cfg.sun_strength = 1.0
        cfg.sun_color = [1.0, 0.90, 0.75]
        cfg.ambient_strength = 0.30
        cfg.ambient_color = [0.42, 0.48, 0.62]
        cfg.sky_tint = [0.40, 0.58, 0.88]
        cfg.fog_distance = 1900.0
    elif 17.5 <= h < 19.5:
        # Golden Hour / Sunset
        t = (h - 17.5) / 2.0
        cfg.preset_name = "sunset"
        cfg.sun_strength = 1.0 - t * 0.3
        cfg.sun_color = [1.0, 0.70 - t * 0.3, 0.40 - t * 0.2]
        cfg.ambient_strength = 0.22 - t * 0.05
        cfg.ambient_color = [0.45, 0.30, 0.45]
        cfg.sky_tint = [0.38, 0.28, 0.48]
        cfg.sky_glow_color = [1.0, 0.50, 0.20]
        cfg.fog_distance = 1200.0
    elif 19.5 <= h < 21.5:
        # Dusk / Twilight
        cfg.preset_name = "dusk"
        cfg.sun_strength = 0.25
        cfg.sun_color = [0.65, 0.35, 0.45]
        cfg.ambient_strength = 0.12
        cfg.ambient_color = [0.22, 0.22, 0.38]
        cfg.sky_tint = [0.18, 0.16, 0.30]
        cfg.night_world_gain = 0.35
        cfg.fog_distance = 900.0
    else:
        # Night / Midnight
        cfg.preset_name = "night"
        cfg.sun_strength = 0.18  # Soft moon light
        cfg.sun_color = [0.55, 0.65, 0.85]
        cfg.ambient_strength = 0.08
        cfg.ambient_color = [0.12, 0.15, 0.25]
        cfg.sky_tint = [0.08, 0.10, 0.18]
        cfg.night_world_gain = 0.70
        cfg.fog_distance = 800.0

    return cfg


def _old_preset(name: str, base_world: str = "c1") -> EnvironmentConfig:
    n = name.lower().strip()
    if n == "dawn":
        return _old_time_of_day(6.0, base_world=base_world)
    elif n == "morning":
        return _old_time_of_day(9.0, base_world=base_world)
    elif n == "noon":
        return _old_time_of_day(12.5, base_world=base_world)
    elif n == "afternoon":
        return _old_time_of_day(15.5, base_world=base_world)
    elif n in ("sunset", "golden_hour"):
        return _old_time_of_day(18.2, base_world=base_world)
    elif n == "dusk":
        return _old_time_of_day(20.0, base_world=base_world)
    elif n == "night":
        return _old_time_of_day(23.5, base_world=base_world)
    elif n in ("pitch_black", "stealth"):
        cfg = _old_time_of_day(1.0, base_world=base_world)
        cfg.preset_name = "pitch_black"
        cfg.sun_strength = 0.04
        cfg.ambient_strength = 0.03
        cfg.night_world_gain = 0.95
        cfg.sky_tint = [0.03, 0.04, 0.07]
        cfg.fog_distance = 500.0
        return cfg
    elif n in ("rain", "storm", "thunderstorm"):
        cfg = _old_time_of_day(14.0, base_world=base_world)
        cfg.preset_name = "storm"
        cfg.sun_strength = 0.45
        cfg.sun_color = [0.75, 0.80, 0.85]
        cfg.ambient_strength = 0.25
        cfg.ambient_color = [0.35, 0.40, 0.45]
        cfg.sky_tint = [0.25, 0.30, 0.38]
        cfg.fog_distance = 700.0
        cfg.rain_intensity = 0.85
        cfg.wet_reflection = 0.90
        cfg.has_lightning = True
        return cfg
    elif n in ("dust", "sandstorm"):
        cfg = _old_time_of_day(13.0, base_world=base_world)
        cfg.preset_name = "dust"
        cfg.sun_strength = 0.55
        cfg.sun_color = [1.0, 0.85, 0.60]
        cfg.ambient_strength = 0.35
        cfg.ambient_color = [0.65, 0.50, 0.35]
        cfg.sky_tint = [0.60, 0.48, 0.32]
        cfg.fog_distance = 450.0
        cfg.dust_intensity = 0.80
        cfg.heat_shimmer = 0.50
        return cfg
    elif n in ("smog", "industrial"):
        cfg = _old_time_of_day(11.0, base_world=base_world)
        cfg.preset_name = "smog"
        cfg.sun_strength = 0.50
        cfg.sun_color = [0.85, 0.80, 0.65]
        cfg.ambient_strength = 0.28
        cfg.ambient_color = [0.42, 0.45, 0.38]
        cfg.sky_tint = [0.35, 0.38, 0.32]
        cfg.fog_distance = 600.0
        cfg.smog_intensity = 0.75
        cfg.wet_reflection = 0.40
        return cfg
    elif n in ("volcanic", "caldera"):
        cfg = _old_time_of_day(19.0, base_world=base_world)
        cfg.preset_name = "volcanic"
        cfg.sun_strength = 0.40
        cfg.sun_color = [1.0, 0.50, 0.25]
        cfg.ambient_strength = 0.20
        cfg.ambient_color = [0.35, 0.22, 0.20]
        cfg.sky_tint = [0.22, 0.15, 0.15]
        cfg.fog_distance = 650.0
        cfg.volcanic_ash = 0.70
        cfg.lava_glow = 0.85
        return cfg
    elif n in ("interior", "bunker", "sealed"):
        cfg = _old_default(preset_name="interior", is_interior=True)
        cfg.sun_strength = 0.0
        cfg.ambient_strength = 0.15
        cfg.ambient_color = [0.30, 0.32, 0.35]
        cfg.sky_tint = [0.0, 0.0, 0.0]
        cfg.fog_distance = 300.0
        cfg.horizon_low = 0.0
        cfg.horizon_high = 0.0
        cfg.rain_intensity = 0.0
        cfg.has_lightning = False
        return cfg
    else:
        return _old_time_of_day(18.0, base_world=base_world)


# --- End of the frozen part ---


def _values(environment: EnvironmentConfig) -> dict[str, Any]:
    """What a preset sets. Placed lights belong to the map, so a preset leaves them."""
    values = environment.to_dict()
    del values["env_lights"]
    return values


def _light(values: dict[str, Any]) -> str:
    """The values without the preset's name, which doesn't change the light, to compare by."""
    return repr([(name, value) for name, value in values.items() if name != "preset_name"])


def replaced_lighting(base_world: str) -> list[dict[str, Any]]:
    """Every old preset and time of day whose values changed, with the values it has now.

    Each entry has a `title` to show, the `old` values to look for and the `new` ones. All old
    values differ from each other, and no new ones equal another entry's old ones.
    """
    candidates = [
        (title, _old_preset(name, base_world), get_environment_preset(name, base_world))
        for name, title in PRESET_TITLES
    ]
    candidates.append(("the default lighting", _old_default(), EnvironmentConfig()))
    for step in range(24 * STEPS_PER_HOUR):
        hour = step / STEPS_PER_HOUR
        title = f"the time {step // STEPS_PER_HOUR:02d}:{step % STEPS_PER_HOUR * 15:02d}"
        candidates.append((title, _old_time_of_day(hour, base_world=base_world),
                           solve_time_of_day(hour, base_world=base_world)))
    entries = []
    seen = set()
    for title, old, new in candidates:
        old_values, new_values = _values(old), _values(new)
        light = _light(old_values)
        if light in seen or light == _light(new_values):
            continue
        seen.add(light)
        entries.append({"title": title, "old": old_values, "new": new_values})
    return entries
