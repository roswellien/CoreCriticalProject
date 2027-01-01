"""What a person reads about the movements of a fitted mech, on authored reports."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from donor_movement_messages import movement_messages  # noqa: E402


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


if __name__ == "__main__":
    unittest.main()
