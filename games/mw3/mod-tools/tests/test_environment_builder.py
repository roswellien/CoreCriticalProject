"""Unit tests for MW3 Environment, Atmosphere, Weather, and MW34ENV1 binary encoder."""

import math
import struct
import sys
import unittest
from pathlib import Path

TOOLS_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS_ROOT))

from editor.core.environment import (
    ENV_FIELDS,
    EnvironmentConfig,
    LEAST_OPEN_LIGHT,
    LEAST_SHADOW_LIGHT,
    encode_mw34env1,
    get_environment_preset,
    MOST_SUN_TO_SHADOW,
    _brightness,
    horizon_color,
    light_on_open_ground,
    solve_time_of_day,
    validate_environment,
)
from editor.core.old_lighting import (
    PRESET_TITLES,
    RETIRED_PRESET_TITLES,
    _light,
    replaced_lighting,
)


ALL_PRESETS = tuple(name for name, _ in PRESET_TITLES)


class TestEnvironmentBuilder(unittest.TestCase):
    def test_solve_time_of_day_noon(self):
        noon = solve_time_of_day(12.0)
        self.assertAlmostEqual(noon.elevation, 75.0, delta=2.0)
        self.assertAlmostEqual(noon.azimuth, 270.0, delta=2.0)
        self.assertGreater(noon.sun_strength, 1.0)
        self.assertGreater(noon.ambient_strength, 0.3)

    def test_solve_time_of_day_sunset(self):
        sunset = solve_time_of_day(18.0)
        self.assertAlmostEqual(sunset.elevation, 1.0, delta=2.0)
        self.assertAlmostEqual(sunset.azimuth, 0.0, delta=2.0)
        self.assertEqual(sunset.preset_name, "sunset")

    def test_solve_time_of_day_night(self):
        open_light, shadow = light_on_open_ground(solve_time_of_day(0.0))  # Midnight
        self.assertAlmostEqual(open_light, 0.27, delta=0.02)  # c1m2, the game's night mission
        self.assertLess(shadow, 0.5 * open_light)

    def test_no_preset_or_time_of_day_is_too_dark_to_play(self):
        for base in ("c1", "c2", "c3", "c4", "c4b"):
            lights = [(name, get_environment_preset(name, base)) for name in ALL_PRESETS]
            lights += [(f"{step / 4} h", solve_time_of_day(step / 4, base_world=base))
                       for step in range(96)]
            lights.append(("default", EnvironmentConfig()))
            for name, lighting in lights:
                with self.subTest(base=base, light=name):
                    # As saved: the numbers are rounded there.
                    saved = EnvironmentConfig.from_dict(lighting.to_dict())
                    open_light, shadow = light_on_open_ground(saved)
                    self.assertGreaterEqual(open_light, LEAST_OPEN_LIGHT)
                    self.assertGreaterEqual(shadow, LEAST_SHADOW_LIGHT)

    def test_light_on_open_ground_matches_the_games_own_missions(self):
        # c2m1 and the indoor c2m2, with the values of campaign_lighting.hpp, worked out by hand.
        daylight = EnvironmentConfig(elevation=18.0, sun_strength=2.5, sun_color=[1.0, 0.88, 0.65],
                                     ambient_strength=0.39, ambient_color=[0.70, 0.72, 0.80])
        open_light, shadow = light_on_open_ground(daylight)
        self.assertAlmostEqual(open_light, 1.024, places=3)
        self.assertAlmostEqual(shadow, 0.338, places=3)
        indoors = EnvironmentConfig(elevation=90.0, sun_strength=2.0, ambient_strength=0.18,
                                    ambient_color=[0.65, 0.62, 0.52], is_interior=True)
        self.assertAlmostEqual(light_on_open_ground(indoors)[0], 0.187, places=3)

    def test_presets_keep_a_clear_order_of_brightness(self):
        light = {name: light_on_open_ground(get_environment_preset(name))[0]
                 for name in ALL_PRESETS}
        order = ("noon", "sunset", "dusk", "night", "pitch_black")
        for brighter, darker in zip(order, order[1:]):
            self.assertGreater(light[brighter], 1.15 * light[darker], (brighter, darker))
        for name in ("dawn", "sunset", "dusk"):
            self.assertGreater(light[name], 1.5 * LEAST_OPEN_LIGHT)
        self.assertGreater(light["noon"], light["morning"])
        self.assertGreater(light["morning"], light["sunset"])

    def test_surfaces_without_sunlight_are_bright_by_day_and_dim_at_night(self):
        gain = {name: get_environment_preset(name).night_world_gain for name in ALL_PRESETS}
        for name in ("morning", "noon", "afternoon", "storm", "dust", "smog"):
            self.assertEqual(gain[name], 1.0, name)
        self.assertGreater(gain["sunset"], gain["dusk"])
        self.assertGreater(gain["dusk"], gain["night"])
        self.assertLess(gain["night"], 0.3)
        self.assertLessEqual(gain["pitch_black"], gain["night"])
        self.assertEqual(EnvironmentConfig().night_world_gain, 1.0)
        self.assertEqual(EnvironmentConfig.from_dict({}).night_world_gain, 1.0)

    def test_the_light_changes_evenly_through_the_day(self):
        for step in range(96):
            before = light_on_open_ground(solve_time_of_day(step / 4))
            after = light_on_open_ground(solve_time_of_day((step + 1) / 4 % 24))
            with self.subTest(hour=step / 4):
                self.assertLess(max(before[0], after[0]), 1.6 * min(before[0], after[0]))

    def test_every_light_has_a_sky_that_fits(self):
        # The horizon as the game draws it, in the sun's direction and opposite it.
        for base in ("c1", "c2", "c3", "c4", "c4b"):
            for name in ALL_PRESETS:
                if name == "interior":
                    continue
                env = EnvironmentConfig.from_dict(get_environment_preset(name, base).to_dict())
                for toward_sun in (True, False):
                    red, green, blue = horizon_color(env, toward_sun)
                    with self.subTest(base=base, light=name, toward_sun=toward_sun):
                        # Never black, and never darker than the ground needs to stand out.
                        self.assertGreater(max(red, green, blue), 0.07)
                        if name in ("morning", "noon", "storm", "night", "pitch_black"):
                            self.assertLess(red, blue)  # Blue or grey, never orange.
                        if name == "afternoon":
                            self.assertLess(red, 1.15 * blue)  # A little warm at most.
                        if name in ("dawn", "sunset") and toward_sun:
                            self.assertGreater(red, 1.4 * blue)
                        if name in ("night", "pitch_black"):
                            self.assertLess(blue, 0.2)
                        if name in ("morning", "noon", "afternoon"):
                            self.assertGreater(green, 0.45)

    def test_horizon_color_matches_the_games_own_mission(self):
        # c2m1, with the values of campaign_lighting.hpp, worked out by hand from sun_scene.frag.
        daylight = EnvironmentConfig(elevation=18.0, sky_glow_color=[1.0, 0.9, 0.7],
                                     sky_glow_strength=0.7, sky_glow_focus=2.0,
                                     sky_grade=[0.75, 0.80, 0.85], haze_color=[0.55, 0.52, 0.45])
        for value, expected in zip(horizon_color(daylight, True), (0.921, 0.854, 0.710)):
            self.assertAlmostEqual(value, expected, places=3)
        for value, expected in zip(horizon_color(daylight, False), (0.469, 0.443, 0.384)):
            self.assertAlmostEqual(value, expected, places=3)

    def test_a_sun_straight_overhead_has_no_side(self):
        overhead = EnvironmentConfig(elevation=90.0)
        self.assertEqual(horizon_color(overhead, True), horizon_color(overhead, False))
        for value, expected in zip(horizon_color(overhead, True), (0.528, 0.585, 0.681)):
            self.assertAlmostEqual(value, expected, places=3)

    def test_a_file_with_one_end_of_the_horizon_is_still_read(self):
        for lighting in ({"horizon_high": 0.02}, {"horizon_low": 0.5},
                         {"is_interior": True, "horizon_high": 0.0}):
            with self.subTest(lighting=lighting):
                read = EnvironmentConfig.from_dict(lighting)
                validate_environment(read)

    def test_a_low_sun_does_not_glare(self):
        # A wall facing a low sun gets all of its light, the ground next to it almost none.
        for step in range(96):
            env = solve_time_of_day(step / 4)
            _, shadow = light_on_open_ground(env)
            if env.elevation < 20.0:
                with self.subTest(hour=step / 4):
                    self.assertLessEqual(env.sun_strength * _brightness(env.sun_color),
                                         MOST_SUN_TO_SHADOW * shadow + 0.01)

    def test_old_presets_are_found_by_their_numbers_and_lead_to_the_new_ones(self):
        for base in ("c1", "c2", "c3", "c4", "c4b"):
            entries = replaced_lighting(base)
            for name, title in PRESET_TITLES + RETIRED_PRESET_TITLES:
                new = get_environment_preset(name, base).to_dict()
                del new["env_lights"]
                found = [entry for entry in entries if entry["title"] == title]
                # One entry for each earlier version with other numbers.
                self.assertIn(len(found), (1, 2), title)
                for entry in found:
                    self.assertEqual(entry["new"], new)
            old = [_light(entry["old"]) for entry in entries]
            self.assertEqual(len(set(old)), len(old))  # One answer for every saved light.
            self.assertFalse(set(old) & {_light(entry["new"]) for entry in entries})

    def test_the_old_presets_keep_their_numbers(self):
        # As saved by the editor of both earlier versions, on c2.
        def old(title):
            names = ("sun_strength", "ambient_strength", "night_world_gain", "azimuth")
            return [tuple(entry["old"][name] for name in names)
                    for entry in replaced_lighting("c2") if entry["title"] == title]

        self.assertEqual(old("Dusk"), [(0.25, 0.12, 0.35, 30.0), (1.453, 0.489, 0.6, 30.0)])
        self.assertEqual([values[:3] for values in old("Night")][0], (0.18, 0.08, 0.7))
        self.assertEqual([values[:3] for values in old("Very dark night")][0], (0.04, 0.03, 0.95))
        self.assertEqual([values[2] for values in old("Noon")], [0.0, 1.0])
        self.assertEqual(old("the time 20:15")[0][0], 0.25)
        self.assertEqual(len(old("the default lighting")), 2)
        # The same light on a base where compass north is the other way.
        turned = [entry["old"]["azimuth"] for entry in replaced_lighting("c4")
                  if entry["title"] == "Dusk"]
        self.assertEqual(turned, [210.0, 210.0])

    def test_indoors_is_read_but_not_offered(self):
        self.assertNotIn("interior", dict(PRESET_TITLES))
        self.assertTrue(get_environment_preset("interior").is_interior)

    def test_presets_exist_and_apply(self):
        presets = ["dawn", "morning", "noon", "sunset", "dusk", "night", "storm", "dust", "smog", "volcanic", "interior"]
        for p in presets:
            cfg = get_environment_preset(p)
            self.assertEqual(cfg.preset_name, p)
            if p == "interior":
                self.assertTrue(cfg.is_interior)
                self.assertEqual(cfg.sun_strength, 0.0)
            elif p == "storm":
                self.assertGreater(cfg.rain_intensity, 0.8)
                self.assertTrue(cfg.has_lightning)
            elif p == "volcanic":
                self.assertGreater(cfg.volcanic_ash, 0.5)

    def test_encode_mw34env1_binary_format(self):
        cfg = get_environment_preset("storm")
        data = encode_mw34env1("c1m1", cfg)

        self.assertTrue(data.startswith(b"MW34ENV1"))

        ptr = 8
        count = struct.unpack_from("<I", data, ptr)[0]
        self.assertEqual(count, 1)
        ptr += 4

        ident_len = struct.unpack_from("<I", data, ptr)[0]
        ptr += 4
        ident = data[ptr : ptr + ident_len].decode("ascii")
        ptr += ident_len
        self.assertEqual(ident, "c1m1")

        # Unpack each field in ENV_FIELDS order
        cfg_dict = cfg.to_dict()
        for name, f_count, low, high in ENV_FIELDS:
            if f_count == 0:
                val = struct.unpack_from("<I", data, ptr)[0]
                ptr += 4
                self.assertEqual(bool(val), bool(cfg_dict[name]), f"Mismatch for {name}")
            elif f_count == 1:
                val = struct.unpack_from("<f", data, ptr)[0]
                ptr += 4
                self.assertAlmostEqual(val, float(cfg_dict[name]), places=2, msg=f"Mismatch for {name}")
            else:
                vals = list(struct.unpack_from("<" + "f" * f_count, data, ptr))
                ptr += 4 * f_count
                for i in range(f_count):
                    self.assertAlmostEqual(vals[i], float(cfg_dict[name][i]), places=2, msg=f"Mismatch for {name}[{i}]")

        lights_count = struct.unpack_from("<I", data, ptr)[0]
        self.assertEqual(lights_count, 0)

    # Ours (#1019): assert the rendered vector, not just agreement between two solvers.
    def test_dawn_noon_and_sunset_face_the_bases_compass(self):
        for base in ("c1", "c2", "t1", "c3", "c4", "c4b"):
            east = -1.0 if base in ("c1", "c2", "t1") else 1.0
            for hour, horizontal, elevation in (
                (6.0, (east, 0.0), 1.0),
                (12.0, (0.0, east), 75.0),
                (18.0, (-east, 0.0), 1.0),
            ):
                with self.subTest(base=base, hour=hour):
                    lighting = solve_time_of_day(hour, base_world=base)
                    azimuth = math.radians(lighting.azimuth)
                    height = math.radians(lighting.elevation)
                    direction = (math.cos(height) * math.cos(azimuth), math.sin(height),
                                 math.cos(height) * math.sin(azimuth))
                    expected = (horizontal[0] * math.cos(math.radians(elevation)),
                                math.sin(math.radians(elevation)),
                                horizontal[1] * math.cos(math.radians(elevation)))
                    for actual, wanted in zip(direction, expected, strict=True):
                        self.assertAlmostEqual(actual, wanted, places=6)
        self.assertEqual(solve_time_of_day(6.0).azimuth, 180.0)

    def test_presets_use_the_base_but_saved_angles_do_not_change(self):
        for name in ("dawn", "noon", "dusk", "storm", "dust", "smog", "volcanic", "night"):
            first = get_environment_preset(name, "c1")
            opposite = get_environment_preset(name, "c4b")
            with self.subTest(name=name):
                self.assertEqual(opposite.azimuth, (first.azimuth + 180.0) % 360.0)
        for azimuth in (-360.0, -27.5, 0.0, 115.123, 360.0):
            saved = EnvironmentConfig.from_dict({"azimuth": azimuth})
            self.assertEqual(saved.azimuth, azimuth)
            self.assertEqual(saved.to_dict()["azimuth"], azimuth)
        narrow_horizon = EnvironmentConfig(horizon_low=0.2, horizon_high=0.20001)
        restored = EnvironmentConfig.from_dict(narrow_horizon.to_dict())
        self.assertEqual(restored.horizon_high, narrow_horizon.horizon_high)

    def test_encoder_and_project_reader_refuse_every_invalid_numeric_field(self):
        for name, count, low, high in ENV_FIELDS:
            values = (None, "true", 0, 2) if count == 0 else (
                float("nan"), float("inf"), -float("inf"), low - 1.0, high + 1.0
            )
            for value in values:
                candidate = EnvironmentConfig()
                invalid = [value] * count if count > 1 else value
                setattr(candidate, name, invalid)
                with self.subTest(name=name, value=value):
                    with self.assertRaises(ValueError):
                        encode_mw34env1("map", candidate)
                    with self.assertRaises(ValueError):
                        EnvironmentConfig.from_dict({name: invalid})
            if count > 1:
                for length in (0, 2, 4):
                    candidate = EnvironmentConfig()
                    setattr(candidate, name, [low] * length)
                    with self.subTest(name=name, length=length), self.assertRaises(ValueError):
                        encode_mw34env1("map", candidate)
        for change in (
            {"time_of_day": 25.0}, {"time_of_day": float("nan")},
            {"horizon_low": 0.5, "horizon_high": 0.4},
            {"horizon_low": 0.2, "horizon_high": 0.2000000001},
            {"env_lights": [[[0.0] * 4] * 3] * 65},
            {"env_lights": [[[0.0] * 4] * 2]},
            {"env_lights": [[[0.0] * 3] * 3]},
            {"env_lights": [[[0, 0, 0, -1], [0] * 4, [0] * 4]]},
            {"env_lights": [[[0] * 4, [float("inf")] * 4, [0] * 4]]},
            {"env_lights": [[[0] * 4, [0] * 4, [65] * 4]]},
        ):
            with self.subTest(change=change), self.assertRaises(ValueError):
                EnvironmentConfig.from_dict(change)


if __name__ == "__main__":
    unittest.main()
