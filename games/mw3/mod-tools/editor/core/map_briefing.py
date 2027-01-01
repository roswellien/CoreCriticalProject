"""A map's own briefing text: the `map_briefing.zrd` record of its world's reader.zbd.

The briefing screen (runtime/mw3-re/src/mech3/briefing.cpp) builds its dialog from
one section of briefing.zrd, and on an added world may use one section of the map's
own `map_briefing.zrd` record instead. That section is in briefing.zrd's own form:
the base world's map picture and dialog chrome, and the map's lines as
BACKGROUND_TEXT. It has no SOUND key, so the screen plays no voice and shows no map
steps (read_script returns at once without one). The text is plain ASCII: the
screen draws a text as a format string, so a '%' would read arguments that are not
there, and a leading MSG_ would be read as one of the game's own message ids.
"""

from __future__ import annotations

import copy
from typing import Any

# Ours: the record's name in the map's own reader.zbd, and its one section's name.
# The original never asks for either name.
RECORD_NAME = "map_briefing.zrd"
SECTION_NAME = "map_briefing"

# The menus' screen is 640x480 (the briefing draws its version line at 640, 480),
# and the text's font is 16 pixels tall, about 8 pixels per character: 640 / 8 = 80
# characters fit one line.
MAX_LINE_CHARS = 80
# The text starts 40 pixels from the top, and each 16-pixel line takes 18 pixels
# with its leading. The buttons sit at the bottom of the 480-pixel screen, so the
# lines above them number (480 - 40 - 60) / 18, about 21: cap them at 20.
MAX_LINES = 20

# Where the text block sits, and the font the lines use. A line's place on the screen
# is its BACKGROUND_TEXT entry's x and y.
TEXT_X = 40
TEXT_TOP = 40
LINE_HEIGHT = 18
FONT_FACE = "Arial"
FONT_HEIGHT = 16
FONT_COLOR = [255, 255, 255]


class BriefingError(Exception):
    """A refusal of a map's briefing text: one of briefing_problems' sentences."""


def _lines_problems(lines: list[str]) -> list[str]:
    """Why the text's lines are refused, each sentence naming its line."""
    problems: list[str] = []
    if len(lines) > MAX_LINES:
        problems.append(
            f"Briefing text has {len(lines)} lines; the screen shows at most {MAX_LINES}."
        )
    for number, line in enumerate(lines, start=1):
        if len(line) > MAX_LINE_CHARS:
            problems.append(
                f"Briefing text line {number} has {len(line)} characters; "
                f"at most {MAX_LINE_CHARS} fit the 640-pixel screen."
            )
        # The stock fonts and reader strings have no Unicode contract.
        if any(not 0x20 <= ord(character) <= 0x7E for character in line):
            problems.append(
                f"Briefing text line {number} needs plain ASCII text (characters 0x20 to 0x7E)."
            )
        if "%" in line:
            # The screen's set_text takes the text as a printf format (briefing.cpp's
            # log FIX): a '%' would read arguments that are not there.
            problems.append(f"Briefing text line {number} must not contain '%'.")
        if line.startswith("MSG_"):
            # The screen reads such a line as the id of one of its own texts.
            problems.append(f"Briefing text line {number} must not start with 'MSG_'.")
    return problems


def _text_problems(text: Any) -> list[str]:
    """Why one briefing text is refused. Empty text writes no record, so it is no fault."""
    if text is None:
        return []
    if not isinstance(text, str):
        return ["Briefing text must be a string."]
    if not text.strip():
        return []
    return _lines_problems(text.split("\n"))


def briefing_problems(objectives: Any) -> list[str]:
    """Why the objectives' briefing_text is refused; read no game files."""
    if not isinstance(objectives, dict):
        return []
    return _text_problems(objectives.get("briefing_text"))


def _document_record(document: Any) -> list[Any]:
    """The one record of a briefing.zrd document, in the form the game's files have."""
    if (
        not isinstance(document, list)
        or len(document) != 1
        or not isinstance(document[0], list)
        or len(document[0]) % 2 != 0
    ):
        raise BriefingError(
            "briefing.zrd: the cached document doesn't hold one record of names and values."
        )
    return document[0]


def _named_value(record: list[Any], name: str) -> Any:
    """The value of a name in a record, scanning the name slots as the game's find does."""
    for place in range(0, len(record) - 1, 2):
        if record[place] == name:
            return record[place + 1]
    return None


def _base_section(
    document: Any, base: str, mission_number: int, has_instant_action: bool
) -> list[Any]:
    """The base world's own briefing section: the mission's, else Instant Action's,
    else the default one. The map picture and the dialog chrome come from it."""
    names = [f"brief_{base}{mission_number}"]
    if has_instant_action:
        names.append(f"brief_ia{base}1")
    names.append("default")
    record = _document_record(document)
    for name in names:
        value = _named_value(record, name)
        if isinstance(value, list):
            return value
    raise BriefingError(
        "briefing.zrd: the cached briefing has no section to take the map picture from."
    )


def compile_briefing(
    text: Any,
    base_briefing_document: Any,
    *,
    base: str,
    mission_number: int,
    has_instant_action: bool,
) -> list[Any] | None:
    """The map_briefing.zrd record for the briefing text, or None when the text is empty.

    `base_briefing_document` is the cached briefing.zrd document of the global reader.
    Raises BriefingError with the first of the text's refusals, or when the cached
    briefing.zrd has no section to build on.
    """
    problems = _text_problems(text)
    if problems:
        raise BriefingError(problems[0])
    if not isinstance(text, str) or not text.strip():
        return None  # no text: no record is written
    section = _base_section(base_briefing_document, base, mission_number, has_instant_action)
    record: list[Any] = []
    # The dialog chrome, copied whole so the map picture, buttons and cursor keep
    # the base world's own form and images. IMAGE_PATH is where those images are.
    for name in ("IMAGE_PATH", "MAP", "BACKGROUND_IMAGES", "BUTTONS", "CURSOR"):
        value = _named_value(section, name)
        if value is not None:
            record += [name, copy.deepcopy(value)]
    fonts = _named_value(section, "FONTS")
    fonts = list(fonts) if isinstance(fonts, list) else []
    font_ids = [
        entry[0]
        for entry in fonts
        if isinstance(entry, list)
        and entry
        and isinstance(entry[0], int)
        and not isinstance(entry[0], bool)
    ]
    # Our own font, with an id the base section's fonts don't use, so the buttons
    # keep theirs and only the text lines take ours.
    our_font_id = 1 + max(font_ids, default=0)
    # The last item is the shadow, which keeps the text readable over the map picture.
    our_font = [our_font_id, FONT_FACE, FONT_HEIGHT, list(FONT_COLOR), 1]
    record += ["FONTS", [*copy.deepcopy(fonts), our_font]]
    lines = text.split("\n")
    record += [
        "BACKGROUND_TEXT",
        [
            [line, TEXT_X, TEXT_TOP + index * LINE_HEIGHT, our_font_id]
            for index, line in enumerate(lines)
            if line.strip()  # A blank line only leaves its gap.
        ],
    ]
    # No SOUND: the screen then plays no voice and shows no map steps.
    return [SECTION_NAME, record]
