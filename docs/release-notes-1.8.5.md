# MechWarrior 3 Rebuild 1.8.5 (2026-11-30)

Lancemates and the field bases fixed, old copies left by earlier Setups
cleared, and the SETUP reminder at every start.

## Fixed

- **A lancemate sent to the field bases a second time powers up again.**
  Ordering a lancemate to repair while it was already on its way, or being
  repaired, left the lancemate powered down on the dock for the rest of the
  mission, and FOLLOW didn't wake it. It now finishes the one repair and
  powers up. A second repair order after the bases have been called again
  asks them for it once more. This is part of bug fixes.
- **A lancemate waiting for the field base point says so.** When you stand
  on the field base point, a lancemate sent to repair stops about 30 meters
  out until the point clears, as in the original, with nothing to say why. After a
  few seconds the message line now says "<name>: waiting for the field base
  point to clear", once per order, with the pilot's name as the game shows
  it. This is part of SMALL FIXES.
- **The mouse wheel scrolls only the list under the pointer.** On the
  salvage screen, after moving an item, a notch scrolled both lists until
  the pointer had crossed the other one.
- **Moving the game files into a folder inside their own folder is
  refused** before anything is touched. Done across disks, it could leave
  the game without its files.
- **Two setups running at once no longer spoil each other's copy of the
  game files.**
- **Linux: a system that names no folder for settings and saves**
  (XDG_DATA_HOME set but empty) now gets the usual default folder, made and
  used, instead of a copy that saved nothing. When even that can't be made,
  the game says so, names the folder, and quits.

## New

- **The game counts its installs and updates.** When it is set up for the
  first time, or updated (from the menu, by the launcher, or by installing
  a newer version yourself), it sends one message to the rebuild's website
  with only the game's name, the old and new version numbers, what did the
  update and where the download came from. Nothing about you or your
  computer is sent. To turn it off, add the line `send_counts=0` to
  `mw3.cfg` in your saves folder.
- **Windows: old copies an earlier Setup left behind are cleared.** A
  MechWarrior 3 folder from an earlier Setup that no uninstaller points to
  any more is tidied at the game's start and by the new Setup: only the
  files the rebuild installed there, each checked against the record of
  what was installed, are removed. Anything else in it, your own files
  included, stays, and what stayed is said once in the menu's corner.
- **The SETUP reminder shows at every start,** started from the launcher
  too, for a few seconds in the corner, then fades.
- **Started from the launcher, the game shows UPDATE AVAILABLE in its corner
  when the launcher knows of a newer version,** and sends you back to the
  launcher to get it. Started on its own, it keeps its own update check.
- **The game's log records each order you give your lance,** the lancemate
  it went to, and whether it was taken, or why not (no field bases in the
  mission, the bases busy, no target, and so on). Play doesn't change; it
  helps when you report a problem.

## Versions

- MechWarrior 3: 1.8.5. Your pilots, saves, settings, mods and game files are
  kept.
