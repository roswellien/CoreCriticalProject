"""Turn a gait report into messages for a person who has never heard of gaits.

A warning says that the person has to change something. A note only explains what Studio did.
"""

MOVEMENT_WORDS = {
    "stand": "standing",
    "step": "turning on the spot",
    "walk": "walking",
    "trot": "trotting",
    "run": "running",
    "limp": "limping",
}

# What can be wrong when Studio looks at every moment of a movement.
VISIBLE_PROBLEMS = {
    "reach_clamps": "the legs are too short for the steps",
    "joints_or_lengths": "a leg comes apart",
    "knee_direction": "a knee bends the wrong way",
    "sole_penetration": "a foot sinks into the ground",
    "ground_support": "the mech floats above the ground",
    "stance_slip": "a foot slides while it stands on the ground",
}

# Messages of donor_gaits.py and donor_gait_check.py that real mechs ran into, in words that fit
# into a sentence.
PLAIN_MESSAGES = {
    "Standing sole is not on the ground.": "a foot does not stand on the ground",
    "The foot comes down at another moment than on the MW3 mech.": (
        "a foot comes down at another moment than on the MW3 mech"
    ),
}


def _join(words):
    """Return "a", "a and b" or "a, b and c"."""
    words = list(words)
    if len(words) < 2:
        return "".join(words)
    return ", ".join(words[:-1]) + " and " + words[-1]


def _describe_failure(failure):
    problems = [
        VISIBLE_PROBLEMS.get(row["check"], row["check"]) for row in failure.get("failures", [])
    ]
    if problems:
        return _join(dict.fromkeys(problems))
    if failure["message"] in PLAIN_MESSAGES:
        return PLAIN_MESSAGES[failure["message"]]
    # The other texts are for developers, so they only follow the plain part of the message.
    return f"{failure['message'].rstrip('.')} ({failure['side']}, frame {failure['frame']:g})"


def _refusal_message(gait_report):
    failure = gait_report["attempts"][-1]
    movement = MOVEMENT_WORDS.get(failure["gait"], "the standing pose")
    return (
        "This mech can't be exported yet, because its movements don't work. Choose another MW3 "
        f"mech to move like, then press Fit again. The problem is {movement}: "
        f"{_describe_failure(failure)}."
    )


def _changed_steps(movements):
    """Describe the movements that had to change because the legs are too short."""
    for name, result in movements.items():
        changes = []
        if result["reduction"] >= 0.005:
            changes.append(f"its steps are {result['reduction']:.0%} shorter than the MW3 mech's")
        if result["hip_drop"] > 0:
            changes.append(f"its body is {result['hip_drop']:.2f} units lower")
        if changes:
            yield (
                f"When {MOVEMENT_WORDS[name]}, {_join(changes)}. "
                "Otherwise its legs could not reach the ground."
            )


def step_rate_note(rate):
    """Say how much faster or slower the mech steps than the MW3 mech at the same speed."""
    note = (
        f"At this size the mech steps {rate['walk']:.1f} times as fast as the MW3 mech when walking "
        f"and {rate['top_speed']:.1f} times as fast at top speed. A taller mech steps slower."
    )
    run_share = rate["stock_run_share"]
    if run_share < 1:
        note += (
            " At top speed it plays its full run, while the MW3 mech mixes "
            f"{1 - run_share:.0%} trot and {run_share:.0%} run."
        )
    return note


def movement_messages(gait_report):
    """Return the warnings and the notes for a finished gait report."""
    if not gait_report["accepted"]:
        return [_refusal_message(gait_report)], []
    notes = list(_changed_steps(gait_report["movements"]))
    if "step_rate" in gait_report:
        notes.append(step_rate_note(gait_report["step_rate"]))
    capped = (gait_report.get("transitions") or {}).get("capped")
    if capped:
        notes.append(
            "The MW3 mech can go faster than its normal top speed when "
            f"{_join(MOVEMENT_WORDS[name] for name in capped)}. Imported mechs can't do that yet."
        )
    still_parts = {name for parts in gait_report.get("left_out", {}).values() for name in parts}
    if any("toe" in name for name in still_parts):
        notes.append("The toes don't bend, because each imported foot is one piece.")
    return [], notes
