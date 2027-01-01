# MechWarrior 3 Rebuild 1.10.0 (2026-12-03)

A gamepad's d-pad and triggers bind as buttons, and a HOTAS's buttons up to
63 bind.

## New

- **A gamepad's d-pad and triggers bind like buttons** (issue #14). The
  original saw a pad's d-pad only as the free look and its triggers only as
  the throttle, so a pad couldn't reach enough commands. In the controls
  screen's joystick column they now bind like any button, shown as D-pad Up,
  D-pad Right, D-pad Down, D-pad Left, Left Trigger and Right Trigger (a
  trigger counts as pressed halfway down). A d-pad direction bound to a
  command stops moving the view, and a trigger bound to one stops moving the
  throttle; the ones you leave unbound work as before.
- **Joystick buttons up to 63 bind.** The original read ten buttons and the
  rebuild fifteen; a HOTAS has more, and a player's buttons past that
  couldn't be bound. Now every button up to 63 binds in the controls screen,
  and the controls file keeps it. The original and older rebuilds read a
  button past 15 in that file as a different button or none.
- **A stick or HOTAS your computer sees as a gamepad has all its buttons.**
  Only the buttons its gamepad mapping names used to count, so the rest did
  nothing. They are now buttons 17 and up. An ordinary pad's buttons bind as
  before.

## Fixed

- **LAUNCH no longer pauses before a mission.** From Operation 1's fourth
  mission on, the start waited a moment while the map of the ground your
  lancemates find their way by was made around you. It is now made as it is
  first needed, over the first moments of play. They walk the same.
- **The mobile field bases forget the last mission's dock point when a
  mission starts.** It pointed at memory that mission had let go. Nothing in
  the game read it before your next MFB call set it again, so play is
  unchanged.
- **Windows: a program the game starts holds none of its open files.** The
  movie helper, a download and the setup no longer keep the game's log or a
  file being written in use while they run.

## For modders

- **The checker reads more of a mod.** `tools/weapon-patch` in the source
  now checks a mech's definition, its models and its sounds, the
  `targets.zrd`, `aiv.zrd` and `detail.zrd` files and the mission scripts,
  and every message name in the reader files against `Mech3Msg.dll`. Notes
  the stock files raise too are marked "also in the stock game".

## Versions

- MechWarrior 3: 1.10.0. Your pilots, saves, settings, mods and game files
  are kept.
