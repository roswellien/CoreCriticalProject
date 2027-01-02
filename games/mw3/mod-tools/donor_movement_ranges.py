"""Decide whether an installed MW3 mech's movement can be given to an imported mech.

Each movement (walk, trot, run and so on) has a range of speeds in which the game plays
it: the "trans" pair in the mech's definition. Some MW3 mechs go above 1, their normal
top speed, but the game's pack check refuses such a mech. An exported mech therefore
keeps the lower bound and gets an upper bound of at most 1.
"""

import math

BLENDED_MOVEMENTS = ("stand", "step", "walk", "trot", "run")
MOVEMENTS = BLENDED_MOVEMENTS + ("limp",)
HIGHEST_BOUND = 1.0

# What the game uses when a definition has no range, and the bounds it always sets itself.
# Both must match runtime/mw3-re/src/upgrades/mods/mech_source.cpp.
NATIVE_RANGES = {
    "stand": (0.0, 0.01),
    "step": (0.0, 0.04),
    "walk": (0.02, 0.45),
    "trot": (0.41, 0.85),
    "run": (0.75, 1.0),
    "limp": (0.0, 1.0),
}


class MovementRangesError(ValueError):
    """This MW3 mech can't be used; the message says why in plain words."""

    def __init__(self, movement, message):
        super().__init__(message)
        self.movement = movement


def _find(node, name):
    """Return the value after `name` in a decoded definition of nested lists."""
    if not isinstance(node, list):
        return None
    for index, value in enumerate(node[:-1]):
        if value == name:
            return node[index + 1]
    for value in node:
        found = _find(value, name)
        if found is not None:
            return found
    return None


def _saved_range(definition, movement):
    block = _find(_find(definition, "motion"), movement)
    saved = _find(block, "trans")
    if saved is None:
        return NATIVE_RANGES[movement]
    is_pair = isinstance(saved, list) and len(saved) == 2
    if not is_pair or not all(type(x) in (int, float) and math.isfinite(x) for x in saved):
        raise MovementRangesError(movement, f"Its {movement} speed range can't be read.")
    lower, upper = map(float, saved)
    if not 0 <= lower <= upper:
        raise MovementRangesError(movement, f"Its {movement} speed range is not valid.")
    return lower, upper


def run_share_at_top_speed(ranges):
    """How much of the MW3 mech's own movement at normal top speed is its run; the rest is trot.

    Where two ranges overlap the game mixes both movements. A capped trot ends at 1, so the
    imported mech plays its run alone there, while the MW3 mech may still be mixing.
    """
    run_starts = ranges["played"]["run"][0]
    trot_ends = ranges["capped"].get("trot", ranges["played"]["trot"][1])
    if trot_ends <= HIGHEST_BOUND:
        return 1.0
    return (HIGHEST_BOUND - run_starts) / (trot_ends - run_starts)


def movement_ranges(definition):
    """Return the ranges to export, or raise MovementRangesError.

    `saved` holds the values for the exported definition, `played` what the game makes of
    them, and `capped` the original upper bound of every movement that was lowered.
    """
    saved, capped = {}, {}
    for movement in MOVEMENTS:
        lower, upper = _saved_range(definition, movement)
        if upper > HIGHEST_BOUND:
            if lower >= HIGHEST_BOUND:
                raise MovementRangesError(
                    movement,
                    f"Its {movement} only starts at {lower:g} times normal top speed. "
                    "Imported mechs can't use that yet.",
                )
            capped[movement] = upper
            upper = HIGHEST_BOUND
        saved[movement] = (lower, upper)

    played = dict(saved)
    played["stand"] = (saved["stand"][0], 0.01)
    played["step"] = (0.0, 0.05)
    played["walk"] = (0.02, saved["walk"][1])
    for movement, following in zip(BLENDED_MOVEMENTS, BLENDED_MOVEMENTS[1:] + (None,)):
        lower, upper = played[movement]
        if lower >= upper:
            raise MovementRangesError(movement, f"Its {movement} has an empty speed range.")
        if following and upper <= played[following][0]:
            raise MovementRangesError(
                movement, f"Its {movement} ends before its {following} begins."
            )
    return {"saved": saved, "played": played, "capped": capped}
