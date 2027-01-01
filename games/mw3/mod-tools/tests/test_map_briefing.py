"""The map's own briefing text: its refusals and the map_briefing.zrd record it builds."""

from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from editor.core import map_briefing, map_objectives  # noqa: E402
from editor.core.map_pack import MapPackProject  # noqa: E402


def pairs(record: list) -> dict:
    """A record's names and values as a dict, for readable assertions."""
    return dict(zip(record[::2], record[1::2], strict=True))


def make_briefing_document() -> list:
    """The form of the game's briefing.zrd, with made-up sections."""
    return [
        [
            "brief_c11",
            [
                "IMAGE_PATH", ["made\\up\\folder"],
                "MAP", ["c1m1"],
                "BACKGROUND_IMAGES", [["map_c1m1", 0, 0]],
                "FONTS", [[1, "Arial", 14, [200, 200, 200]]],
                "BUTTONS", ["TRANSPORT_PROGRESS", ["slider", [10, 440, 620, 20]]],
                "CURSOR", ["BITMAP", ["cursor"], "CENTER", [1], "CAPTURE", [1]],
                "BACKGROUND_TEXT", [["MSG_STOCK", 40, 40, 1]],
                "SOUND", ["briefing_c1m1", "MARKERS", [["circle", ["at", [100, 100]]]]],
            ],
            "brief_iac11",
            [
                "MAP", ["c1ia1"],
                "FONTS", [[1, "Arial", 14, [200, 200, 200]], [2, "Arial", 18, [255, 255, 0]]],
                "BUTTONS", ["TRANSPORT_PROGRESS", ["slider", [0, 440, 640, 20]]],
            ],
            "default",
            [
                "MAP", ["map_default"],
                "BUTTONS", ["TRANSPORT_PROGRESS", ["slider", [0, 0, 1, 1]]],
            ],
            "BRIEFINGDIALOG",
            ["BUTTONS", ["ABORT", ["button"]]],
        ]
    ]


class BriefingTextTests(unittest.TestCase):
    def test_plain_ascii_lines_are_accepted(self):
        text = "Hold the ridge.\nWait for the evac.\nLast line!"
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": text}), [])
        self.assertEqual(map_briefing.briefing_problems({}), [])
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": None}), [])
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": ""}), [])
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": "  \n \n"}), [])
        self.assertEqual(map_briefing.briefing_problems("not an object"), [])

    def test_a_non_string_is_refused(self):
        problems = map_briefing.briefing_problems({"briefing_text": 12})
        self.assertEqual(problems, ["Briefing text must be a string."])

    def test_too_many_lines_are_refused(self):
        text = "\n".join(f"line {number}" for number in range(21))
        problems = map_briefing.briefing_problems({"briefing_text": text})
        self.assertEqual(len(problems), 1)
        self.assertIn("21 lines", problems[0])
        self.assertIn("at most 20", problems[0])
        text = "\n".join(f"line {number}" for number in range(20))
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": text}), [])

    def test_a_word_longer_than_a_line_is_refused_naming_its_line(self):
        text = "ok\n" + "x" * 81
        problems = map_briefing.briefing_problems({"briefing_text": text})
        self.assertEqual(len(problems), 1)
        self.assertIn("line 2", problems[0])
        self.assertIn("81 characters", problems[0])
        self.assertIn("at most 80", problems[0])
        text = "x" * 80
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": text}), [])

    def test_long_lines_wrap_at_a_space_and_typed_breaks_stay(self):
        first = " ".join(["word"] * 16)  # 79 characters: "word word ..."
        text = first + " tail\n\nnext"
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": text}), [])
        self.assertEqual(map_briefing.screen_lines(text), [first, "tail", "", "next"])

    def test_the_line_limit_counts_wrapped_lines(self):
        two_line_text = " ".join(["word"] * 17)
        text = "\n".join([two_line_text] * 10)
        self.assertEqual(map_briefing.briefing_problems({"briefing_text": text}), [])
        problems = map_briefing.briefing_problems({"briefing_text": text + "\none more"})
        self.assertEqual(len(problems), 1)
        self.assertIn("21 lines", problems[0])

    def test_a_wrapped_line_may_not_start_with_msg(self):
        text = "x" * 78 + " MSG_OBJECTIVE"
        problems = map_briefing.briefing_problems({"briefing_text": text})
        self.assertEqual(problems, ["Briefing text line 1 must not start with 'MSG_'."])

    def test_the_shipped_sample_map_has_a_usable_briefing(self):
        sample = Path(__file__).resolve().parents[4] / (
            "mods/map-packs/iron_ridge_outpost/project.json"
        )
        if not sample.is_file():
            self.skipTest("the sample map is not part of this copy")
        objectives = json.loads(sample.read_text(encoding="utf-8"))["objectives"]
        self.assertTrue(objectives["briefing_text"])
        self.assertEqual(map_briefing.briefing_problems(objectives), [])

    def test_non_ascii_a_percent_and_msg_are_refused(self):
        for text, needle in (
            ("caf\u00e9", "plain ASCII"),
            ("100% sure", "'%'"),
            ("MSG_OBJECTIVE", "'MSG_'"),
        ):
            with self.subTest(text=text):
                problems = map_briefing.briefing_problems({"briefing_text": text})
                self.assertEqual(len(problems), 1)
                self.assertIn(needle, problems[0])
                self.assertIn("line 1", problems[0])

    def test_check_objectives_reports_the_same_refusal(self):
        project = MapPackProject(
            pack_id="p", pack_title="t", assets=[], objectives={"briefing_text": "100% sure"}
        )
        problems = map_objectives.check_objectives(project)
        self.assertTrue(any("Briefing text" in problem and "'%'" in problem for problem in problems))
        project.objectives = {"briefing_text": "Hold the ridge."}
        self.assertEqual(map_objectives.check_objectives(project), [])


class CompileBriefingTests(unittest.TestCase):
    def compile(self, text, document=None, **kwargs):
        arguments = {"base": "c1", "mission_number": 1, "has_instant_action": True}
        arguments.update(kwargs)
        return map_briefing.compile_briefing(
            text, make_briefing_document() if document is None else document, **arguments
        )

    def test_empty_text_writes_no_record(self):
        for text in (None, "", "   ", "\n\n"):
            with self.subTest(text=text):
                self.assertIsNone(self.compile(text))

    def test_a_wrapped_line_gets_its_own_row(self):
        section = pairs(self.compile("x" * 50 + " " + "y" * 50)[1])
        rows = section["BACKGROUND_TEXT"]
        self.assertEqual([row[0] for row in rows], ["x" * 50 + " ", "y" * 50 + " "])
        self.assertEqual(rows[1][2] - rows[0][2], map_briefing.LINE_HEIGHT)

    def test_a_refused_text_raises_its_first_problem(self):
        with self.assertRaises(map_briefing.BriefingError) as caught:
            self.compile("100% sure\n" + "x" * 81)
        self.assertIn("'%'", str(caught.exception))
        with self.assertRaises(map_briefing.BriefingError):
            self.compile(12)

    def test_the_record_is_one_section_in_briefing_zrds_own_form(self):
        record = self.compile("Hold the ridge.\nWait for the evac.")
        # The record is one name and its section; the caller wraps it as the document.
        self.assertEqual(len(record), 2)
        self.assertEqual(record[0], map_briefing.SECTION_NAME)
        section = pairs(record[1])
        # The base world's mission section is the chrome's source: its map picture,
        # images, buttons and cursor are copied whole.
        # Without IMAGE_PATH the screen wouldn't find the picture.
        self.assertEqual(section["IMAGE_PATH"], ["made\\up\\folder"])
        self.assertEqual(section["MAP"], ["c1m1"])
        self.assertEqual(section["BACKGROUND_IMAGES"], [["map_c1m1", 0, 0]])
        self.assertEqual(
            section["BUTTONS"], ["TRANSPORT_PROGRESS", ["slider", [10, 440, 620, 20]]]
        )
        self.assertEqual(
            section["CURSOR"], ["BITMAP", ["cursor"], "CENTER", [1], "CAPTURE", [1]]
        )
        # The base font stays for the buttons; ours is appended with a fresh id.
        self.assertEqual(section["FONTS"], [
            [1, "Arial", 14, [200, 200, 200]],
            [2, "Arial", 16, [255, 255, 255], 1],
        ])
        # The lines are BACKGROUND_TEXT entries at their own places, in our font.
        self.assertEqual(section["BACKGROUND_TEXT"], [
            ["Hold the ridge.", 40, 40, 2],
            ["Wait for the evac.", 40, 58, 2],
        ])
        # No SOUND: no voice and no map steps. And no stock text is copied.
        self.assertNotIn("SOUND", section)
        self.assertNotIn("MSG_STOCK", str(section))

    def test_a_blank_line_only_leaves_its_gap(self):
        section = pairs(self.compile("First.\n\nThird.")[1])
        self.assertEqual(section["BACKGROUND_TEXT"], [
            ["First. ", 40, 40, 2],
            ["Third. ", 40, 76, 2],
        ])

    def test_the_section_comes_from_the_mission_then_ia_then_default(self):
        document = make_briefing_document()
        record = self.compile("x", document, has_instant_action=True)
        self.assertEqual(pairs(record[1])["MAP"], ["c1m1"])  # brief_c11 wins
        # Without the mission's own section, Instant Action's is next.
        place = document[0].index("brief_c11")
        del document[0][place:place + 2]  # a name and its value go together
        record = self.compile("x", document, has_instant_action=True)
        section = pairs(record[1])
        self.assertEqual(section["MAP"], ["c1ia1"])
        # The IA section's fonts take ids 1 and 2, so ours is 3.
        self.assertEqual(section["FONTS"][-1], [3, "Arial", 16, [255, 255, 255], 1])
        # On a base without Instant Action the default section is the fallback.
        record = self.compile("x", document, has_instant_action=False)
        section = pairs(record[1])
        self.assertEqual(section["MAP"], ["map_default"])
        self.assertEqual(section["FONTS"], [[1, "Arial", 16, [255, 255, 255], 1]])

    def test_a_section_without_a_map_picture_still_builds(self):
        document = [["default", ["BUTTONS", ["TRANSPORT_PROGRESS", ["slider"]]]]]
        record = self.compile("x", document)
        section = pairs(record[1])
        self.assertNotIn("MAP", section)
        self.assertEqual(section["BACKGROUND_TEXT"], [["x ", 40, 40, 1]])

    def test_a_line_is_never_one_of_the_games_field_names(self):
        # The game searches the whole section for a field's name, text lines included.
        rows = pairs(self.compile("SOUND\nBACKGROUND_VIDEOS\nHold on.")[1])["BACKGROUND_TEXT"]
        self.assertEqual(
            [row[0] for row in rows], ["SOUND ", "BACKGROUND_VIDEOS ", "Hold on."]
        )

    def test_an_ampersand_is_stored_as_the_game_draws_it(self):
        rows = pairs(self.compile("Hold & defend\nA&&B")[1])["BACKGROUND_TEXT"]
        self.assertEqual([row[0] for row in rows], ["Hold && defend", "A&&&&B "])

    def compile_with_fonts(self, font_ids):
        document = make_briefing_document()
        section = document[0][1]
        fonts = [[font_id, "Arial", 14, [200, 200, 200]] for font_id in font_ids]
        section[section.index("FONTS") + 1] = fonts
        return pairs(self.compile("Hold on.", document)[1])

    def test_the_fonts_id_stays_inside_the_games_array(self):
        section = self.compile_with_fonts([1, 19])
        self.assertEqual(section["FONTS"][-1][0], 2)
        self.assertEqual(section["BACKGROUND_TEXT"][0][3], 2)

    def test_a_base_with_no_room_for_a_font_is_refused(self):
        self.assertEqual(len(self.compile_with_fonts(range(18))["FONTS"]), 19)
        with self.assertRaisesRegex(map_briefing.BriefingError, "no room"):
            self.compile_with_fonts(range(19))

    def test_a_section_without_the_loading_bar_is_passed_over(self):
        document = make_briefing_document()
        document[0][1] = []
        self.assertEqual(pairs(self.compile("x", document)[1])["MAP"], ["c1ia1"])
        document = [["default", ["MAP", ["m"], "BUTTONS", ["ABORT", ["button"]]]]]
        with self.assertRaisesRegex(map_briefing.BriefingError, "loading bar"):
            self.compile("x", document)

    def test_a_document_without_any_section_is_refused(self):
        document = [["BRIEFINGDIALOG", ["BUTTONS", ["ABORT", ["button"]]]]]
        with self.assertRaisesRegex(map_briefing.BriefingError, "no section"):
            self.compile("x", document)
        with self.assertRaisesRegex(map_briefing.BriefingError, "one record"):
            self.compile("x", [["a", ["b"]], ["c", ["d"]]])
        with self.assertRaisesRegex(map_briefing.BriefingError, "one record"):
            self.compile("x", "not a document")


if __name__ == "__main__":
    unittest.main()
