"""Environment, Atmospheric Lighting, and Weather Engine.

Implements the time-of-day solver, atmospheric sky/fog models, dynamic weather channels,
and binary serialization for the native engine's MW34ENV1 binary lighting catalog.
"""

import json
import math
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Any, List, Optional, Tuple

# Field definition matching tools/remaster-launcher/mission_lighting.py wire contract
ENV_FIELDS = [
    ('azimuth', 1, -360.0, 360.0),
    ('elevation', 1, 0.0, 90.0),
    ('sun_color', 3, 0.0, 4.0),
    ('sun_strength', 1, 0.0, 4.0),
    ('ambient_color', 3, 0.0, 4.0),
    ('ambient_strength', 1, 0.0, 2.0),
    ('night_world_gain', 1, 0.0, 1.0),
    ('sky_tint', 3, 0.0, 4.0),
    ('sky_brightness', 1, 0.0, 4.0),
    ('sky_glow_color', 3, 0.0, 4.0),
    ('sky_glow_strength', 1, 0.0, 4.0),
    ('sky_glow_focus', 1, 0.0, 20.0),
    ('sky_grade', 3, 0.0, 1.0),
    ('horizon_low', 1, 0.0, 0.9),
    ('horizon_high', 1, 0.0, 1.0),
    ('haze_color', 3, 0.0, 1.0),
    ('haze_scale', 3, 0.0, 4.0),
    ('fog_distance', 1, 0.0, 10000.0),
    ('shadows', 0, 0, 1),
    ('shadow_range', 1, 0.0, 10000.0),
    ('shadow_bias', 1, 0.0, 10.0),
    ('shadow_darkness', 1, 0.0, 1.0),
    ('rain_intensity', 1, 0.0, 1.0),
    ('wet_reflection', 1, 0.0, 1.0),
    ('has_lightning', 0, 0, 1),
    ('valley_fog_altitude', 1, -10000.0, 10000.0),
    ('valley_fog_density', 1, 0.0, 4.0),
    ('dust_intensity', 1, 0.0, 1.0),
    ('smog_intensity', 1, 0.0, 1.0),
    ('heat_shimmer', 1, 0.0, 1.0),
    ('volcanic_ash', 1, 0.0, 1.0),
    ('lava_glow', 1, 0.0, 1.0),
    ('is_interior', 0, 0, 1),
]


# What the renderer multiplies the ambient light by on an SDR display, and once more indoors.
SDR_AMBIENT_GAIN = 1.2
SDR_INDOOR_GAIN = 1.4

# The least light a preset may leave on open ground, in the open and in shadow. It is that of the
# darkest outdoor missions of the game (c3m4, c4m1): darker than that nobody can find the way.
LEAST_OPEN_LIGHT = 0.12
LEAST_SHADOW_LIGHT = 0.09

# The strongest sun in the game's own missions (c1m1, 7 degrees above the horizon). A sun on the
# horizon lights flat ground very little, however strong it is.
STRONGEST_SUN = 3.2

# The sun's colour times its strength, against the light in shadow. A low sun shines flat on tanks,
# walls and the cockpit: much above this they glare while the ground stays dark.
MOST_SUN_TO_SHADOW = 7.0

# The light from sunset to sunrise: hours after noon, the sun's or moon's light on open ground,
# the light in shadow, and the brightness of surfaces the sun doesn't light (night_world_gain:
# 1 by day, about 0.24 at night in the game's own missions).
LOW_LIGHT = (
    (5.5, 0.27, 0.26, 1.0),     # 17:30, the sun still stands 10 degrees high
    (6.0, 0.04, 0.26, 0.9),     # 18:00, the sun sets and the sky still lights the ground
    (8.0, 0.184, 0.136, 0.6),   # 20:00, dusk: darker than sunset, brighter than night
    (9.5, 0.17, 0.095, 0.24),   # 21:30, full moonlight, as in the night mission c1m2
    (17.0, 0.17, 0.095, 0.24),  # 05:00
    (18.0, 0.04, 0.19, 0.8),    # 06:00, the sun rises
    (19.0, 0.34, 0.26, 1.0),    # 07:00, the morning's own light
)


@dataclass
class EnvironmentConfig:
    """Full atmosphere, lighting and dynamic weather configuration."""

    preset_name: str = "sunset"
    time_of_day: float = 18.0  # Hours [0.0 .. 24.0]

    # Sun / Moon Direction & Lighting
    azimuth: float = 235.0
    elevation: float = 28.0
    sun_color: List[float] = field(default_factory=lambda: [1.0, 0.75, 0.5])
    sun_strength: float = 0.90
    ambient_color: List[float] = field(default_factory=lambda: [0.38, 0.32, 0.45])
    ambient_strength: float = 0.22
    # Brightness of world surfaces the sun does not light: 1 by day, lower at night.
    night_world_gain: float = 1.0

    # Sky & Horizon
    sky_tint: List[float] = field(default_factory=lambda: [0.75, 0.84, 0.98])
    sky_brightness: float = 1.0
    sky_glow_color: List[float] = field(default_factory=lambda: [1.0, 0.95, 0.85])
    sky_glow_strength: float = 0.4
    sky_glow_focus: float = 2.0
    # Brightness, saturation and haze of the sky away from the sun: with 0 it is black there.
    sky_grade: List[float] = field(default_factory=lambda: [0.85, 0.85, 0.95])
    horizon_low: float = 0.03
    horizon_high: float = 0.28

    # Haze & Distance Fog
    # The horizon, the far ground, and every part of the sky without painted clouds.
    haze_color: List[float] = field(default_factory=lambda: [0.52, 0.58, 0.68])
    haze_scale: List[float] = field(default_factory=lambda: [1.0, 1.0, 1.0])
    fog_distance: float = 1200.0

    # Shadows
    shadows: bool = True
    shadow_range: float = 400.0
    shadow_bias: float = 0.005
    shadow_darkness: float = 0.75

    # Dynamic Weather Effects
    rain_intensity: float = 0.0        # 0.0 to 1.0
    wet_reflection: float = 0.0        # 0.0 to 1.0
    has_lightning: bool = False
    valley_fog_altitude: float = 0.0
    valley_fog_density: float = 0.0
    dust_intensity: float = 0.0        # 0.0 to 1.0
    smog_intensity: float = 0.0        # 0.0 to 1.0
    heat_shimmer: float = 0.0          # 0.0 to 1.0
    volcanic_ash: float = 0.0          # 0.0 to 1.0
    lava_glow: float = 0.0             # 0.0 to 1.0
    is_interior: bool = False

    # Environmental point/directional light sources
    env_lights: List[List[List[float]]] = field(default_factory=list)

    # Legacy compatibility aliases
    @property
    def strength(self) -> float:
        return self.sun_strength

    @strength.setter
    def strength(self, val: float) -> None:
        self.sun_strength = val

    @property
    def ambient(self) -> float:
        return self.ambient_strength

    @ambient.setter
    def ambient(self, val: float) -> None:
        self.ambient_strength = val

    def to_dict(self) -> Dict[str, Any]:
        validate_environment(self)  # Ours (#1019): saved projects obey the binary bounds too.
        return {
            "preset_name": self.preset_name,
            "time_of_day": round(self.time_of_day, 2),
            "azimuth": self.azimuth,
            "elevation": self.elevation,
            "sun_color": [round(c, 3) for c in self.sun_color],
            "sun_strength": round(self.sun_strength, 3),
            "ambient_color": [round(c, 3) for c in self.ambient_color],
            "ambient_strength": round(self.ambient_strength, 3),
            "night_world_gain": round(self.night_world_gain, 3),
            "sky_tint": [round(c, 3) for c in self.sky_tint],
            "sky_brightness": round(self.sky_brightness, 3),
            "sky_glow_color": [round(c, 3) for c in self.sky_glow_color],
            "sky_glow_strength": round(self.sky_glow_strength, 3),
            "sky_glow_focus": round(self.sky_glow_focus, 3),
            "sky_grade": [round(c, 3) for c in self.sky_grade],
            # Ours (#1019): rounding can collapse an otherwise valid narrow horizon interval.
            "horizon_low": self.horizon_low,
            "horizon_high": self.horizon_high,
            "haze_color": [round(c, 3) for c in self.haze_color],
            "haze_scale": [round(c, 3) for c in self.haze_scale],
            "fog_distance": round(self.fog_distance, 1),
            "shadows": bool(self.shadows),
            "shadow_range": round(self.shadow_range, 1),
            "shadow_bias": round(self.shadow_bias, 4),
            "shadow_darkness": round(self.shadow_darkness, 3),
            "rain_intensity": round(self.rain_intensity, 3),
            "wet_reflection": round(self.wet_reflection, 3),
            "has_lightning": bool(self.has_lightning),
            "valley_fog_altitude": round(self.valley_fog_altitude, 1),
            "valley_fog_density": round(self.valley_fog_density, 3),
            "dust_intensity": round(self.dust_intensity, 3),
            "smog_intensity": round(self.smog_intensity, 3),
            "heat_shimmer": round(self.heat_shimmer, 3),
            "volcanic_ash": round(self.volcanic_ash, 3),
            "lava_glow": round(self.lava_glow, 3),
            "is_interior": bool(self.is_interior),
            "env_lights": self.env_lights,
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "EnvironmentConfig":
        # Ours (#1019): validate before coercion can hide an invalid flag or number.
        candidate = cls()
        # A file with only one end of the horizon gets the widest other end, which always fits.
        if "horizon_low" in data:
            candidate.horizon_high = 1.0
        if "horizon_high" in data:
            candidate.horizon_low = 0.0
        for name, _, _, _ in ENV_FIELDS:
            if name in data:
                setattr(candidate, name, data[name])
        candidate.sun_strength = data.get("sun_strength", data.get("strength", 0.90))
        candidate.ambient_strength = data.get("ambient_strength", data.get("ambient", 0.22))
        candidate.time_of_day = data.get("time_of_day", 18.0)
        candidate.env_lights = data.get("env_lights", [])
        validate_environment(candidate)
        return cls(
            preset_name=data.get("preset_name", "sunset"),
            time_of_day=float(data.get("time_of_day", 18.0)),
            azimuth=float(data.get("azimuth", 235.0)),
            elevation=float(data.get("elevation", 28.0)),
            sun_color=list(data.get("sun_color", [1.0, 0.75, 0.5])),
            sun_strength=float(data.get("sun_strength", data.get("strength", 0.90))),
            ambient_color=list(data.get("ambient_color", [0.38, 0.32, 0.45])),
            ambient_strength=float(data.get("ambient_strength", data.get("ambient", 0.22))),
            night_world_gain=float(data.get("night_world_gain", 1.0)),
            sky_tint=list(data.get("sky_tint", [0.75, 0.84, 0.98])),
            sky_brightness=float(data.get("sky_brightness", 1.0)),
            sky_glow_color=list(data.get("sky_glow_color", [1.0, 0.95, 0.85])),
            sky_glow_strength=float(data.get("sky_glow_strength", 0.4)),
            sky_glow_focus=float(data.get("sky_glow_focus", 2.0)),
            sky_grade=list(data.get("sky_grade", [0.85, 0.85, 0.95])),
            horizon_low=float(candidate.horizon_low),
            horizon_high=float(candidate.horizon_high),
            haze_color=list(data.get("haze_color", [0.52, 0.58, 0.68])),
            haze_scale=list(data.get("haze_scale", [1.0, 1.0, 1.0])),
            fog_distance=float(data.get("fog_distance", 1200.0)),
            shadows=bool(data.get("shadows", True)),
            shadow_range=float(data.get("shadow_range", 400.0)),
            shadow_bias=float(data.get("shadow_bias", 0.005)),
            shadow_darkness=float(data.get("shadow_darkness", 0.75)),
            rain_intensity=float(data.get("rain_intensity", 0.0)),
            wet_reflection=float(data.get("wet_reflection", 0.0)),
            has_lightning=bool(data.get("has_lightning", False)),
            valley_fog_altitude=float(data.get("valley_fog_altitude", 0.0)),
            valley_fog_density=float(data.get("valley_fog_density", 0.0)),
            dust_intensity=float(data.get("dust_intensity", 0.0)),
            smog_intensity=float(data.get("smog_intensity", 0.0)),
            heat_shimmer=float(data.get("heat_shimmer", 0.0)),
            volcanic_ash=float(data.get("volcanic_ash", 0.0)),
            lava_glow=float(data.get("lava_glow", 0.0)),
            is_interior=bool(data.get("is_interior", False)),
            env_lights=list(data.get("env_lights", [])),
        )


def _brightness(color: List[float]) -> float:
    """How bright a linear colour looks (the renderer's own weights, sun_lighting.hpp)."""
    return 0.2126 * color[0] + 0.7152 * color[1] + 0.0722 * color[2]


def light_on_open_ground(env: EnvironmentConfig) -> Tuple[float, float]:
    """The light on flat ground, in the open and in shadow, as the game shows it on an SDR display.

    The renderer adds the sun by the sine of its height to the ambient light, and brightens the
    ambient light for SDR (display_ambient in sun_lighting.hpp), more for an indoor map
    (mission_sun_settings in campaign_sun_settings.hpp). Multiplied by the ground texture's
    colour it is what reaches the screen, before the same lift of dark colours for every map.
    """
    sdr_ambient_gain = SDR_AMBIENT_GAIN * (SDR_INDOOR_GAIN if env.is_interior else 1.0)
    shadow = env.ambient_strength * _brightness(env.ambient_color) * sdr_ambient_gain
    if env.is_interior:
        return shadow, shadow  # The game takes an indoor map's sun away.
    sun = env.sun_strength * _brightness(env.sun_color) * math.sin(math.radians(env.elevation))
    return shadow + sun, shadow


def horizon_color(env: EnvironmentConfig, toward_sun: bool) -> List[float]:
    """The sky just above the horizon, on the sun's side or opposite it, as the game draws it.

    The same sum as hazeColor in sun_scene.frag, where the sun's side counts as 1 and the
    opposite side as 0. An indoor map has no sky.
    """
    if env.is_interior:
        return [0.0, 0.0, 0.0]
    elevation = math.radians(env.elevation)
    if math.cos(elevation) < 1e-5:
        # Straight overhead, the sun has no side: the shader counts every direction as half.
        glow = math.exp(-math.pi / 2 * env.sky_glow_focus) + 0.35 * 0.5**3
        haze = (env.sky_grade[2] + 1.0) / 2
    elif toward_sun:
        glow = math.exp(-elevation * env.sky_glow_focus) + 0.35
        haze = 1.0
    else:
        glow = math.exp(-(math.pi - elevation) * env.sky_glow_focus)
        haze = env.sky_grade[2]
    return [
        min(1.0, color * haze + 0.6 * env.sky_glow_strength * glow * glow_color)
        for color, glow_color in zip(env.haze_color, env.sky_glow_color)
    ]


def _set_sky(
    env: EnvironmentConfig,
    *,
    tint: List[float],
    brightness: float,
    haze: List[float],
    glow: List[float],
    glow_strength: float,
    grade: List[float],
) -> None:
    """Set every value of the sky at once, so that no preset keeps another one's by mistake."""
    env.sky_tint = tint
    env.sky_brightness = brightness
    env.haze_color = haze
    env.sky_glow_color = glow
    env.sky_glow_strength = glow_strength
    env.sky_grade = grade


def _set_light(env: EnvironmentConfig, sun: float, shadow: float) -> None:
    """Choose the strengths that give this light on open ground, whatever the colours and height."""
    height = math.sin(math.radians(env.elevation))
    color = _brightness(env.sun_color)
    env.sun_strength = min(
        STRONGEST_SUN, MOST_SUN_TO_SHADOW * shadow / color, sun / (color * height)
    )
    env.ambient_strength = shadow / (_brightness(env.ambient_color) * SDR_AMBIENT_GAIN)


def _set_low_light(env: EnvironmentConfig, hour: float) -> None:
    """The light from sunset to sunrise, sliding evenly from one row of LOW_LIGHT to the next."""
    hours_after_noon = (hour - 12.0) % 24.0
    for start, end in zip(LOW_LIGHT, LOW_LIGHT[1:]):
        if start[0] <= hours_after_noon <= end[0]:
            share = (hours_after_noon - start[0]) / (end[0] - start[0])
            sun, shadow, gain = (
                first + share * (last - first) for first, last in zip(start[1:], end[1:])
            )
            _set_light(env, sun, shadow)
            env.night_world_gain = gain
            return


def solve_time_of_day(
    hour: float, base_azimuth: float = 180.0, base_world: str = "c1"
) -> EnvironmentConfig:
    """Compute realistic sun position, sky temperature, and ambient bounce from 24-hr time."""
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
    cfg = EnvironmentConfig(time_of_day=h, azimuth=(az + offset) % 360.0,
                            elevation=max(1.0, el))

    if 5.0 <= h < 7.0:
        # Dawn / Twilight
        t = (h - 5.0) / 2.0
        cfg.preset_name = "dawn"
        cfg.sun_color = [1.0, 0.55 + t * 0.25, 0.3 + t * 0.3]
        cfg.ambient_color = [0.45, 0.35, 0.60]
        # The yardsticks here are the game's own missions: c1m1 and c4m4 for a low sun.
        _set_sky(
            cfg, tint=[0.72, 0.55, 0.66], brightness=0.85, haze=[0.44, 0.34, 0.36],
            glow=[1.0, 0.62, 0.38], glow_strength=0.7, grade=[0.65, 0.6, 0.75],
        )
        cfg.fog_distance = 1100.0
    elif 7.0 <= h < 11.0:
        # Morning
        cfg.preset_name = "morning"
        cfg.sun_color = [1.0, 0.92, 0.80]
        cfg.ambient_color = [0.60, 0.66, 0.78]
        # From the sunrise's last value at 07:00 to full daylight at nine o'clock.
        day = min(1.0, (h - 7.0) / 2.0)
        _set_light(cfg, 0.34 + 0.46 * day, 0.26 + 0.10 * day)
        # c4m6, a clear morning.
        _set_sky(
            cfg, tint=[0.75, 0.84, 0.98], brightness=1.0, haze=[0.54, 0.58, 0.66],
            glow=[1.0, 0.92, 0.76], glow_strength=0.5, grade=[0.85, 0.85, 0.95],
        )
        cfg.fog_distance = 1800.0
    elif 11.0 <= h < 15.0:
        # High Noon
        cfg.preset_name = "noon"
        cfg.sun_color = [1.0, 0.98, 0.93]
        cfg.ambient_color = [0.66, 0.72, 0.82]
        _set_light(cfg, 1.15, 0.45)
        _set_sky(
            cfg, tint=[0.75, 0.84, 0.98], brightness=1.1, haze=[0.52, 0.58, 0.68],
            glow=[1.0, 0.95, 0.85], glow_strength=0.4, grade=[0.85, 0.85, 0.95],
        )
        cfg.fog_distance = 2500.0
    elif 15.0 <= h < 17.5:
        # Afternoon
        cfg.preset_name = "afternoon"
        cfg.sun_color = [1.0, 0.90, 0.75]
        cfg.ambient_color = [0.64, 0.64, 0.70]
        # The sun sinks: from 0.95 at 15:00 to the sunset's first value at 17:30.
        _set_light(cfg, 0.95 - 0.68 * (h - 15.0) / 2.5, 0.40 - 0.14 * (h - 15.0) / 2.5)
        # c2m1 and c3m2, a warm afternoon.
        _set_sky(
            cfg, tint=[0.78, 0.82, 0.92], brightness=1.0, haze=[0.57, 0.56, 0.58],
            glow=[1.0, 0.88, 0.66], glow_strength=0.5, grade=[0.8, 0.8, 0.9],
        )
        cfg.fog_distance = 1900.0
    elif 17.5 <= h < 19.5:
        # Golden Hour / Sunset
        t = (h - 17.5) / 2.0
        cfg.preset_name = "sunset"
        cfg.sun_color = [1.0, 0.70 - t * 0.3, 0.40 - t * 0.2]
        cfg.ambient_color = [0.45, 0.30, 0.45]
        # c1m1 and c3m3.
        _set_sky(
            cfg, tint=[0.72, 0.46, 0.58], brightness=0.8, haze=[0.44, 0.29, 0.28],
            glow=[1.0, 0.52, 0.24], glow_strength=0.8, grade=[0.55, 0.5, 0.7],
        )
        cfg.fog_distance = 1200.0
    elif 19.5 <= h < 21.5:
        # Dusk / Twilight
        cfg.preset_name = "dusk"
        cfg.sun_color = [0.65, 0.35, 0.45]
        cfg.ambient_color = [0.22, 0.22, 0.38]
        # c3m4, but lighter: c3's own painted clouds are dark and looked nearly black.
        # The glow is the rising moon's here: the sun is already gone.
        _set_sky(
            cfg, tint=[0.45, 0.36, 0.52], brightness=0.8, haze=[0.30, 0.24, 0.34],
            glow=[0.75, 0.55, 0.55], glow_strength=0.25, grade=[0.85, 0.75, 0.95],
        )
        cfg.fog_distance = 900.0
    else:
        # Night / Midnight
        cfg.preset_name = "night"
        cfg.sun_color = [0.55, 0.65, 0.85]
        cfg.ambient_color = [0.12, 0.15, 0.25]
        # c1m2 and c3m5.
        _set_sky(
            cfg, tint=[0.3, 0.38, 0.58], brightness=0.4, haze=[0.065, 0.085, 0.135],
            glow=[0.4, 0.5, 0.72], glow_strength=0.12, grade=[0.8, 0.75, 0.9],
        )
        cfg.fog_distance = 800.0

    if not 7.0 <= h < 17.5:
        _set_low_light(cfg, h)
    return cfg


def get_environment_preset(name: str, base_world: str = "c1") -> EnvironmentConfig:
    """Return configured atmosphere & weather for a named preset."""
    n = name.lower().strip()
    if n == "dawn":
        # Half an hour after sunrise, when the sun reaches the ground.
        return solve_time_of_day(6.5, base_world=base_world)
    elif n == "morning":
        return solve_time_of_day(9.0, base_world=base_world)
    elif n == "noon":
        return solve_time_of_day(12.5, base_world=base_world)
    elif n == "afternoon":
        return solve_time_of_day(15.5, base_world=base_world)
    elif n in ("sunset", "golden_hour"):
        # A little before sunset: after it only the moon would light the map.
        return solve_time_of_day(17.5, base_world=base_world)
    elif n == "dusk":
        return solve_time_of_day(20.0, base_world=base_world)
    elif n == "night":
        return solve_time_of_day(23.5, base_world=base_world)
    elif n in ("pitch_black", "stealth"):
        cfg = solve_time_of_day(1.0, base_world=base_world)
        cfg.preset_name = "pitch_black"
        # Dark, but the ground can just be seen. The name stays for old files.
        _set_light(cfg, 0.075, 0.11)
        cfg.night_world_gain = 0.2
        _set_sky(
            cfg, tint=[0.25, 0.32, 0.48], brightness=0.28, haze=[0.04, 0.052, 0.085],
            glow=[0.36, 0.45, 0.66], glow_strength=0.08, grade=[0.8, 0.75, 0.9],
        )
        cfg.fog_distance = 500.0
        return cfg
    elif n in ("rain", "storm", "thunderstorm"):
        cfg = solve_time_of_day(14.0, base_world=base_world)
        cfg.preset_name = "storm"
        cfg.sun_color = [0.75, 0.80, 0.85]
        cfg.ambient_color = [0.50, 0.56, 0.64]
        _set_light(cfg, 0.25, 0.30)  # Most light comes from the clouds.
        # Darker than c1m4, the overcast mission.
        _set_sky(
            cfg, tint=[0.48, 0.53, 0.6], brightness=0.7, haze=[0.33, 0.36, 0.41],
            glow=[0.7, 0.76, 0.85], glow_strength=0.15, grade=[0.85, 0.8, 0.95],
        )
        cfg.fog_distance = 700.0
        cfg.rain_intensity = 0.85
        cfg.wet_reflection = 0.90
        cfg.has_lightning = True
        return cfg
    elif n in ("dust", "sandstorm"):
        cfg = solve_time_of_day(13.0, base_world=base_world)
        cfg.preset_name = "dust"
        cfg.sun_color = [1.0, 0.85, 0.60]
        cfg.ambient_color = [0.65, 0.54, 0.40]
        _set_light(cfg, 0.45, 0.35)
        # c2m3, with less red: sand, not a sunset.
        _set_sky(
            cfg, tint=[0.72, 0.62, 0.46], brightness=0.85, haze=[0.56, 0.48, 0.37],
            glow=[0.95, 0.8, 0.55], glow_strength=0.35, grade=[0.75, 0.75, 0.85],
        )
        cfg.fog_distance = 450.0
        cfg.dust_intensity = 0.80
        cfg.heat_shimmer = 0.50
        return cfg
    elif n in ("smog", "industrial"):
        cfg = solve_time_of_day(11.0, base_world=base_world)
        cfg.preset_name = "smog"
        cfg.sun_color = [0.85, 0.80, 0.65]
        cfg.ambient_color = [0.52, 0.54, 0.46]
        _set_light(cfg, 0.38, 0.28)
        _set_sky(
            cfg, tint=[0.6, 0.62, 0.52], brightness=0.75, haze=[0.42, 0.42, 0.35],
            glow=[0.85, 0.82, 0.62], glow_strength=0.2, grade=[0.8, 0.75, 0.9],
        )
        cfg.fog_distance = 600.0
        cfg.smog_intensity = 0.75
        cfg.wet_reflection = 0.40
        return cfg
    elif n in ("volcanic", "caldera"):
        cfg = solve_time_of_day(19.0, base_world=base_world)
        cfg.preset_name = "volcanic"
        cfg.sun_color = [1.0, 0.50, 0.25]
        cfg.ambient_color = [0.35, 0.22, 0.20]
        _set_light(cfg, 0.10, 0.17)
        _set_sky(
            cfg, tint=[0.52, 0.34, 0.3], brightness=0.6, haze=[0.27, 0.16, 0.13],
            glow=[1.0, 0.42, 0.18], glow_strength=0.5, grade=[0.65, 0.6, 0.8],
        )
        cfg.fog_distance = 650.0
        cfg.volcanic_ash = 0.70
        cfg.lava_glow = 0.85
        return cfg
    elif n in ("interior", "bunker", "sealed"):
        cfg = EnvironmentConfig(preset_name="interior", is_interior=True)
        cfg.sun_strength = 0.0
        cfg.ambient_strength = 0.35  # About the light of the game's indoor mission c2m2.
        cfg.ambient_color = [0.30, 0.32, 0.35]
        cfg.night_world_gain = 0.0  # As in the game's indoor missions: only lamps light these.
        # No sky and no haze, as in c2m2 and c2m4.
        _set_sky(
            cfg, tint=[0.0, 0.0, 0.0], brightness=0.0, haze=[0.0, 0.0, 0.0],
            glow=[0.0, 0.0, 0.0], glow_strength=0.0, grade=[1.0, 1.0, 1.0],
        )
        cfg.fog_distance = 300.0
        cfg.horizon_low = 0.0
        cfg.horizon_high = 0.0
        cfg.rain_intensity = 0.0
        cfg.has_lightning = False
        return cfg
    else:
        return solve_time_of_day(18.0, base_world=base_world)


# Ours (#1019): both binary and original-lighting writers share these bounds.
def _bounded_number(value: Any, low: float, high: float, name: str) -> None:
    if type(value) not in (int, float) or not low <= value <= high or not math.isfinite(value):
        raise ValueError(f"lighting.{name} must be finite and in [{low}, {high}]")


def validate_environment(env: EnvironmentConfig) -> None:
    """Refuse invalid values rather than silently changing the map maker's lighting."""
    _bounded_number(env.time_of_day, 0.0, 24.0, "time_of_day")
    for name, count, low, high in ENV_FIELDS:
        value = getattr(env, name)
        if count == 0:
            if type(value) is not bool:
                raise ValueError(f"lighting.{name} must be a boolean")
        elif count == 1:
            _bounded_number(value, low, high, name)
        else:
            if not isinstance(value, (list, tuple)) or len(value) != count:
                raise ValueError(f"lighting.{name} must have {count} components")
            for component in value:
                _bounded_number(component, low, high, name)
    if env.horizon_low >= env.horizon_high and not (
        env.is_interior and env.horizon_low == env.horizon_high == 0.0
    ):
        raise ValueError("lighting.horizon_low must be below horizon_high")
    low_on_disk, high_on_disk = struct.unpack(
        "<2f", struct.pack("<2f", env.horizon_low, env.horizon_high)
    )
    if low_on_disk >= high_on_disk and not (
        env.is_interior and low_on_disk == high_on_disk == 0.0
    ):
        raise ValueError("lighting.horizon interval collapses at binary32 precision")
    if not isinstance(env.env_lights, (list, tuple)) or len(env.env_lights) > 64:
        raise ValueError("lighting.env_lights must contain at most 64 lights")
    for light in env.env_lights:
        if not isinstance(light, (list, tuple)) or len(light) != 3:
            raise ValueError("lighting.env_lights needs start, end and color vectors")
        for index, vector in enumerate(light):
            if not isinstance(vector, (list, tuple)) or len(vector) != 4:
                raise ValueError("lighting.env_lights vectors must have four components")
            for component in vector:
                low, high = (0.0, 64.0) if index == 2 else (-1000000.0, 1000000.0)
                _bounded_number(component, low, high, "env_lights")
        _bounded_number(light[0][3], 0.0, 10000.0, "env_lights radius")


def encode_mw34env1(mission_ident: str, env: EnvironmentConfig) -> bytes:
    """Encode an EnvironmentConfig into the byte-exact native MW34ENV1 wire format."""
    validate_environment(env)
    ident_ascii = mission_ident.strip().lower().encode("ascii")
    if not (1 <= len(ident_ascii) <= 16):
        raise ValueError(f"Mission identifier must be 1-16 ASCII bytes: {mission_ident}")
    if any(character not in b"abcdefghijklmnopqrstuvwxyz0123456789_-" for character in ident_ascii):
        raise ValueError("Mission identifier must contain plain letters, digits, '_' or '-'")

    # Build binary stream
    buf = bytearray(b"MW34ENV1")
    buf += struct.pack("<I", 1)  # 1 mission entry

    # Mission ID
    buf += struct.pack("<I", len(ident_ascii))
    buf += ident_ascii

    for name, count, low, high in ENV_FIELDS:
        val = getattr(env, name)
        if count == 0:
            buf += struct.pack("<I", 1 if val else 0)
        elif count == 1:
            buf += struct.pack("<f", float(val))
        else:
            buf += struct.pack("<" + "f" * count, *[float(x) for x in val])

    # Environment lights (0 by default)
    buf += struct.pack("<I", len(env.env_lights))
    for light in env.env_lights:
        for vec in light:
            buf += struct.pack("<4f", *vec)

    return bytes(buf)
