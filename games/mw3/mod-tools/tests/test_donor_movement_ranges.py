"""Which MW3 mechs can lend their movement, and which speed ranges get exported."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from donor_movement_ranges import MovementRangesError, movement_ranges  # noqa: E402


def definition(**ranges):
    motion = []
    for movement, pair in ranges.items():
        motion += [movement, ["trans", list(pair)]]
    return [["animations", ["motion", motion]]]


class MovementRangesTests(unittest.TestCase):
    def test_bushwacker_keeps_its_lower_bounds_and_gets_an_upper_bound_of_one(self):
        result = movement_ranges(
            definition(stand=(0, 0), step=(0.01, 0.03), walk=(0.02, 0.5), trot=(0.35, 1.45),
                       run=(0.8, 1.45))
        )
        self.assertEqual(result["saved"]["trot"], (0.35, 1.0))
        self.assertEqual(result["saved"]["run"], (0.8, 1.0))
        self.assertEqual(result["saved"]["walk"], (0.02, 0.5))
        self.assertEqual(result["capped"], {"trot": 1.45, "run": 1.45})
        self.assertEqual(result["played"]["stand"], (0.0, 0.01))

    def test_mechs_that_only_run_above_normal_speed_are_refused(self):
        for name, run in (("Orion", (1, 1.65)), ("Annihilator", (3, 3)), ("Daishi", (1.2, 1.2))):
            with self.subTest(name=name):
                with self.assertRaisesRegex(MovementRangesError, "normal top speed") as caught:
                    movement_ranges(definition(trot=(0.4, 1.65), run=run))
                self.assertEqual(caught.exception.movement, "run")

    def test_a_definition_without_ranges_uses_the_games_own(self):
        result = movement_ranges([["animations", ["motion", []]]])
        self.assertEqual(result["capped"], {})
        self.assertEqual(result["saved"]["run"], (0.75, 1.0))

    def test_gaps_empty_ranges_and_unreadable_values_are_refused(self):
        bad = {
            "walk ends before its trot": dict(walk=(0.02, 0.3), trot=(0.41, 0.85)),
            "run has an empty": dict(run=(0.8, 0.8)),
            "not valid": dict(run=(0.9, 0.8)),
            "can't be read": dict(run=(0.8, float("nan"))),
        }
        for message, ranges in bad.items():
            with self.subTest(message=message):
                with self.assertRaisesRegex(MovementRangesError, message):
                    movement_ranges(definition(**ranges))


if __name__ == "__main__":
    unittest.main()
