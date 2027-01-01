"""What a person reads about the movements of a fitted mech, on authored reports."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import donor_gait_check  # noqa: E402
import donor_gaits  # noqa: E402
from donor_gaits import step_rate  # noqa: E402
from donor_movement_messages import (  # noqa: E402
    PLAIN_MESSAGES,
    movement_messages,
    step_rate_note,
)


def refused(**failure):
    attempt = {"gait": "run", "side": "left", "frame": 12.0, "message": "Authored."}
    return {"accepted": False, "movements": {}, "attempts": [{**attempt, **failure}]}


class MovementMessageTests(unittest.TestCase):
    def test_a_movement_that_does_not_work_is_a_warning_with_a_next_step(self):
        failures = [{"check": "sole_penetration"}, {"check": "stance_slip"}]
        warnings, notes = movement_messages(refused(failures=failures + failures))
        self.assertEqual(notes, [])
        self.assertEqual(len(warnings), 1)
        self.assertIn("Choose another MW3 mech", warnings[0])
        self.assertTrue(
            warnings[0].endswith(
                "The problem is running: a foot sinks into the ground and a foot slides while it "
                "stands on the ground."
            )
        )
        warnings, _ = movement_messages(refused(gait="reference"))
        self.assertIn("is the standing pose: Authored (left, frame 12).", warnings[0])

    def test_messages_that_real_mechs_ran_into_are_plain(self):
        sources = "".join(
            Path(module.__file__).read_text(encoding="utf-8")
            for module in (donor_gaits, donor_gait_check)
        )
        for message, plain in PLAIN_MESSAGES.items():
            # A message that is reworded there would silently show its developer wording here.
            self.assertIn(f'"{message}"', sources)
            warnings, _ = movement_messages(refused(gait="stand", message=message))
            self.assertTrue(warnings[0].endswith(f"The problem is standing: {plain}."))

    def test_movements_that_work_only_give_notes(self):
        unchanged = {"reduction": 0.0, "hip_drop": 0.0}
        report = {
            "accepted": True,
            "attempts": [],
            "movements": {"walk": unchanged, "run": {"reduction": 0.05, "hip_drop": 0.25}},
            "transitions": {"capped": {"trot": 1.45, "run": 1.45}},
            "left_out": {"walk": {"ltoe01": "one piece"}, "limp": {"lankle": "not shown"}},
        }
        warnings, notes = movement_messages(report)
        self.assertEqual(warnings, [])
        self.assertEqual(len(notes), 3)
        self.assertIn("When running, its steps are 5% shorter", notes[0])
        self.assertIn("its body is 0.25 units lower", notes[0])
        self.assertIn("top speed when trotting and running", notes[1])
        self.assertIn("toes don't bend", notes[2])

        report.update(movements={"walk": unchanged}, transitions=None, left_out={})
        self.assertEqual(movement_messages(report), ([], []))

    def test_the_step_rate_compares_what_both_mechs_play_at_top_speed(self):
        # Loop times and ranges of MW3's Bushwacker and a fitted one. The game itself plays
        # the MW3 mech's mix at top speed in 1/.930 seconds.
        loops = {"walk": (0.45, 0.34), "trot": (0.9056, 0.65), "run": (1.4584, 1.0415)}
        movements = {
            gait: {
                "reduction": 0.0,
                "hip_drop": 0.0,
                "visual": {"stock_loop_seconds": stock, "loop_seconds": own},
            }
            for gait, (stock, own) in loops.items()
        }
        played = {"trot": (0.35, 1.0), "run": (0.8, 1.0)}
        rate = step_rate(movements, {"played": played, "capped": {"trot": 1.45, "run": 1.45}})
        self.assertAlmostEqual(rate["top_speed"] * 1.0415, 1 / 0.930, delta=0.001)
        report = {"accepted": True, "movements": movements, "step_rate": rate}
        warnings, notes = movement_messages(report)
        self.assertEqual(warnings, [])
        self.assertIn(
            "1.3 times as fast as the MW3 mech when walking and 1.0 times as fast at top speed",
            notes[0],
        )
        self.assertIn("mixes 69% trot and 31% run", notes[0])

        rate = step_rate(movements, {"played": played, "capped": {}})
        self.assertAlmostEqual(rate["top_speed"], 1.4003, delta=0.001)
        self.assertNotIn("mixes", step_rate_note(rate))


if __name__ == "__main__":
    unittest.main()
