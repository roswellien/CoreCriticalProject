# MechWarrior 3 Rebuild 1.12.0 (2026-12-09)

Linked fire no longer sticks on a switched-off weapon, the mouse's aim can be
eased as one vector, and the mech lab's armor numbers can be dragged.

## New

- **LINKED FIRE STEPS PAST A SWITCHED-OFF WEAPON** (issue #24). In linked
  fire, a press that couldn't fire, because the current weapon was off (an arm
  weapon turned out of view, a weapon that can't fire under water), left the
  cycle stuck on it until you pressed Next Weapon, which players called a jam.
  The release now steps on to the next weapon and the HUD follows, as Pirate's
  Moon 1.0 does. A reloading weapon still holds the cycle, as before. It is
  one of the SMALL FIXES.
- **A MOUSE VECTOR option** (issue #24), off by default. The aim eases toward
  where you point on each axis on its own, so a small diagonal stroke snapped
  one axis and left the other still easing, and the aim leaned toward the long
  axis. With MOUSE VECTOR on, the two axes ease as one, so the aim keeps your
  stroke's direction all the way. It is the Upgrades page's MOUSE VECTOR row,
  or `mousevector=1` in `mw3.cfg`, or `--mouse-vector` for one run.
- **A LAB DRAG option** (issue #24), off by default. In the mech lab's armor
  page, press a number and drag sideways to step it, one step for each four
  pixels, and the mouse wheel over it steps it too. Every step is the arrow's
  own, so the limits hold. It is the Upgrades page's LAB DRAG row, or
  `labdrag=1` in `mw3.cfg`, or `--lab-drag` for one run.

## Fixed

- **Windows: a crash says where it happened.** The log now names the module
  and the offset that crashed, whether it was a read or a write and at what
  address, and a stack of up to 32 frames, so a report can be traced.

## For players

- **How to get a lancemate repaired at the field bases.** `docs/discoveries.md`
  now says it step by step (issue #3): call the bases first with M M, give the
  order (W then F10, or F11 with one lancemate picked) while they come, stay off
  the point, give one order, and call again at another point for each repair.
  Nothing changed in the game; it works as it did in 1.2.

## Versions

- MechWarrior 3: 1.12.0. Your pilots, saves, settings, mods and game files
  are kept.
