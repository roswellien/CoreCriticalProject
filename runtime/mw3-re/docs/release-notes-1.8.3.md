# MechWarrior 3 Rebuild 1.8.3 (2026-11-28)

MechWarrior 3 on its own now starts the game itself, not the launcher, and
has its own Windows install. A copy of MechWarrior 3 already installed on
your computer is now played where it is. One small fix to the setup menu's
reminder.

## Changed

- **Your installed MechWarrior 3 is played where it is, so keep it
  installed.** The rebuild no longer copies an installed copy before it
  plays: it reads the game files where they are and never writes into
  them (the movies it converts and the 1.2 patch live in the rebuild's own
  folders). If you want to remove the original afterwards, give the setup
  your disc, a disc image or a download instead: those are copied into the
  game's folder. If the installed copy is removed or moved later, the game
  says so ("MechWarrior 3's game files are gone from ...") and asks for
  them again, instead of failing to start.
- **The game files live beside the game.** A disc, image or download is
  copied into the game's own folder (`MechWarrior 3\install`, beside the
  program), not your user folder. Game files an earlier version copied
  into your user folder move there once, on the first start of 1.8.3: a
  quick rename on the same disk; on another disk a checked copy, and only
  when there is room (otherwise they are read where they are). A copy you
  installed yourself is never moved, and nothing moves while the game uses
  another copy you picked. Your settings, pilots, saves and mods
  stay in your user folder.

- **PRECISE MOUSE, a new row on the UPGRADES page (off to start).** The
  mouse moves the aim exactly as far as you move it: no rounding to whole
  pixels, no smoothing. Off, the mouse aims as it always has. A stick and
  the keys are not changed. It is your own setting in a network game, not
  the host's.

## Fixed

- **MechWarrior 3 on its own starts the game, not the launcher.** Its
  Windows shortcut, the Mac app and the Linux AppImage start MechWarrior 3
  (its setup on a first start, then the game). Before, each still opened a
  launcher left over from before the launcher became its own download. The
  BattleTech launcher is its own download, and installs and starts
  MechWarrior 3 too.
- **The Windows Setup of MechWarrior 3 on its own has its own place.** It
  installs as "MechWarrior 3" (in Settings, Apps), and no longer installs
  over the BattleTech launcher or the other way round. A first install goes
  to the BattleTech folder, where the launcher and the other games go:
  `BattleTech\MechWarrior 3` in your own Programs folder (or in Program
  Files, installed for all users), or beside the games already installed
  wherever you put them. Game files copied from your disc or download go in
  that folder's `install` folder. The Setup never installs into a folder
  holding other files, such as the original MechWarrior 3's.
- **A MechWarrior 3 installed on its own before 1.8.3** stays one copy,
  installed for all users as it was. In the old default folder (Program
  Files\MechWarrior 3 Rebuild), the Setup run by hand moves it into
  BattleTech\MechWarrior 3 and makes its Start menu entry, desktop icon
  (only if it had one) and taskbar pin start the game there. In a folder
  you picked, it is updated where it is. Updated from inside the game, it
  is updated where it is and moves at its next update.
- **On the Mac, MechWarrior 3 lives in its own folder.** The disk image
  holds a "MechWarrior 3" folder with the app inside: drag the folder to
  Applications. A MechWarrior 3 app you dragged straight into Applications
  before moves itself into Applications/BattleTech/MechWarrior 3 the next
  time you start it, and starts again from there; its game files go beside
  it.
- **The mouse wheel scrolls the menus' lists with SMALL FIXES off too.** It
  is a convenience, not a change to how the game plays, so it no longer
  sits under a switch.
- **The SETUP reminder in the corner has no ×.** It could not be clicked in
  the game; every click is the game's, and the reminder fades away on its
  own.
- **A crash in a game started from the launcher shows its box again.**
  Since 1.3.0 the launcher told every game it started that the launcher
  would show the crash box, but showed one only for a game inside its own
  AppImage, so a crash elsewhere showed no box at all. The game shows its
  own again.
- **Linux folder copies (an unpacked AppImage) can't update from inside the
  game yet:** UPDATE NOW says the update could not be unpacked, and nothing
  changes. Download the new AppImage instead.

## If you installed MechWarrior 3 on its own before 1.8.3

Download 1.8.3 by hand once: its Windows Setup replaces the old copy (in
the BattleTech folder when it was in the old default), and on the Mac and Linux it replaces the app or AppImage. Copies
before 1.8.3 open the old launcher, whose update offers the BattleTech
launcher instead; taking that is fine too (it keeps your pilots and
settings, and installs MechWarrior 3 for you).

If you unpacked an earlier version yourself (a zip, or an app or AppImage you
put somewhere of your own), you can delete that folder: your pilots and
settings are in your MechWarrior 3 user folder (Windows
`%APPDATA%\BattleTech\MechWarrior 3`, Mac `~/Library/Application
Support/BattleTech/MechWarrior 3`, Linux `~/.local/share/BattleTech/MechWarrior
3`) and stay there. Movies an earlier version converted move into the game's
folder once, so they aren't converted again; music you put in the user
folder's `music` stays there and still plays.

## Versions

- MechWarrior 3: 1.8.3. Your pilots, saves, settings, mods and game files are
  kept.
