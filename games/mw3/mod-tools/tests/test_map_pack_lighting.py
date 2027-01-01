"""Asset-free tests for map_lighting: what an editor is told about a map's lighting."""

from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path

MOD_TOOLS_DIR = Path(__file__).resolve().parent.parent
REPO_ROOT = MOD_TOOLS_DIR.parents[2]
for _import_dir in (str(MOD_TOOLS_DIR), str(REPO_ROOT / "tools" / "packs")):
    if _import_dir not in sys.path:
        sys.path.insert(0, _import_dir)

from editor.core import environment, map_lighting, old_lighting  # noqa: E402


class DescribeLightingTests(unittest.TestCase):
    def setUp(self) -> None:
        # Through JSON, as an editor gets it.
        self.reply = json.loads(json.dumps(map_lighting.describe_lighting(), allow_nan=False))

    def test_every_field_has_its_limits_and_a_default(self) -> None:
        names = [field["name"] for field in self.reply["fields"]]
        self.assertEqual(names, [name for name, *_ in environment.ENV_FIELDS])
        for field in self.reply["fields"]:
            value = self.reply["defaults"][field["name"]]
            with self.subTest(field["name"]):
                if field["count"] == 0:
                    self.assertIsInstance(value, bool)
                    continue
                numbers = value if field["count"] > 1 else [value]
                self.assertEqual(len(numbers), field["count"])
                for number in numbers:
                    self.assertTrue(field["least"] <= number <= field["most"])

    def test_only_the_indoor_switch_has_no_group(self) -> None:
        without = [field["name"] for field in self.reply["fields"] if field["group"] is None]
        self.assertEqual(without, ["is_interior"])

    def test_each_preset_is_known_by_its_own_name(self) -> None:
        # get_environment_preset answers an unknown name with a sunset instead of an error.
        for preset in self.reply["presets"]:
            with self.subTest(preset["id"]):
                self.assertEqual(preset["values"]["preset_name"], preset["id"])

    def test_a_day_has_a_step_for_each_quarter_hour(self) -> None:
        self.assertEqual(
            [values["time_of_day"] for values in self.reply["day"]],
            [step / 4 for step in range(96)],
        )

    def test_the_sun_follows_the_compass_of_the_base(self) -> None:
        # North is the other way round in these worlds, so the sun is half a turn away.
        for base in ("c3", "c4", "c4b"):
            with self.subTest(base):
                other = map_lighting.describe_lighting(base)
                for here, there in zip(self.reply["day"], other["day"]):
                    turn = (there["azimuth"] - here["azimuth"]) % 360
                    self.assertAlmostEqual(turn, 180.0)

    def test_an_unknown_base_is_refused(self) -> None:
        with self.assertRaisesRegex(ValueError, "c9"):
            map_lighting.describe_lighting("c9")

    def test_presets_leave_the_maps_own_lights_alone(self) -> None:
        presets = [preset["values"] for preset in self.reply["presets"]]
        for values in [self.reply["defaults"], *presets, *self.reply["day"]]:
            self.assertNotIn("env_lights", values)

    def test_old_and_new_presets_have_the_same_names(self) -> None:
        self.assertEqual(map_lighting.PRESETS, old_lighting.PRESET_TITLES)

    def test_every_replaced_lighting_leads_to_one_that_is_offered(self) -> None:
        for base in ("c1", "c2", "c3", "c4", "c4b"):
            reply = map_lighting.describe_lighting(base)
            offered = [preset["values"] for preset in reply["presets"]]
            offered += [reply["defaults"], *reply["day"]]
            # An old map can still have a preset that is no longer offered.
            offered += [
                map_lighting._values(environment.get_environment_preset(name, base))
                for name, _ in old_lighting.RETIRED_PRESET_TITLES
            ]
            for entry in reply["replaced"]:
                with self.subTest(base=base, title=entry["title"]):
                    self.assertEqual(entry["old"].keys(), entry["new"].keys())
                    self.assertIn(entry["new"], offered)

    def test_a_field_that_an_old_map_lacks_has_its_old_default(self) -> None:
        self.assertEqual(self.reply["old_defaults"]["night_world_gain"], 0.0)
        self.assertEqual(self.reply["defaults"]["night_world_gain"], 1.0)


if __name__ == "__main__":
    unittest.main()
