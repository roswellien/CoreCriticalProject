# MechWarrior 3 Rebuild 1.8.3 (2026-11-28)

MechWarrior 3 on its own now starts the game itself, not the launcher, and
has its own Windows install. Two small fixes to the setup menu's reminder
and to updates of a Linux folder copy.

## Fixed

- **MechWarrior 3 on its own starts the game, not the launcher.** Its
  Windows shortcut, the Mac app and the Linux AppImage start MechWarrior 3
  (its setup on a first start, then the game). Before, each still opened a
  launcher left over from before the launcher became its own download. The
  BattleTech launcher is its own download, and installs and starts
  MechWarrior 3 too.
- **The Windows Setup of MechWarrior 3 on its own has its own place.** It
  installs as "MechWarrior 3" (in Settings, Apps) to Program
  Files\MechWarrior 3, and no longer installs over the BattleTech launcher
  or the other way round. A MechWarrior 3 installed on its own before 1.8.3
  is replaced in its own folder: one copy, its Start menu entry starting the
  game, a desktop icon only if it had one.
- **The SETUP reminder in the corner has no ×.** It could not be clicked in
  the game; every click is the game's, and the reminder fades away on its
  own.
- **A Linux folder copy keeps its program runnable after an update.**
  Linux folder copies: after updating, run chmod +x mw3 once. The copy
  doing the update still has the old setup kit; from 1.8.3 on, updates keep
  the program runnable.

## If you installed MechWarrior 3 on its own before 1.8.3

Download 1.8.3 by hand once: its Windows Setup replaces the old copy in
place, and on the Mac and Linux it replaces the app or AppImage. Copies
before 1.8.3 open the old launcher, whose update offers the BattleTech
launcher instead; taking that is fine too (it keeps your pilots and
settings, and installs MechWarrior 3 for you).

## Versions

- MechWarrior 3: 1.8.3. Your pilots, saves, settings, mods and game files are
  kept.
