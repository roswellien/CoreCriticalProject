MechWarrior 3 Rebuild for Windows (64-bit)
==========================================

What this is
------------
An unofficial fan rebuild of MechWarrior 3's program: the original game's
logic, rewritten to run on modern Windows without DDrawCompat, dgVoodoo or
other helpers. It is a personal learning project, free and not sold, and is
not affiliated with or endorsed by Microsoft or MicroProse. MechWarrior is a
trademark of Microsoft.

Please report bugs (below).

It contains no part of the game. You need your own MechWarrior 3: an
installed copy (version 1.2 is best; 1.0 plays), the disc, a disc image or a
download of one (.zip, .7z, .rar).

Pirate's Moon has its own rebuild, and the BattleTech launcher can install
and start both; this package is MechWarrior 3 on its own.

Installing
----------
Run the Mech3 Setup and start "MechWarrior 3" from the Start menu or the
desktop. It installs to Program Files\MechWarrior 3 (or, for just you, your
own Programs folder). A MechWarrior 3 Rebuild installed on its own before
1.8.3 is replaced in its own folder.
(Or, from the zip: unzip this folder anywhere (not inside your MechWarrior 3
folder) and run mw3.exe.)

The setup asks for the folder every time. Installing a new version to a
different folder leaves the old folder's files there; delete them yourself.

On the first start:
- It looks for your MechWarrior 3 install (where the original installer put
  it, then Program Files\MicroProse\MechWarrior 3 and usual folders such as
  C:\Games\MechWarrior3, or a game folder put next to the program) and,
  when it finds one, asks USE THESE GAME FILES?: INSTALL copies it into the
  game's own folder (so your copy can be deleted afterwards), and clicking
  the found copy lets you pick other files instead. Hold Shift while the
  game starts to choose again later. You can also name a folder to play
  from as it is:
      mw3.exe "C:\path\to\MechWarrior 3"
- If it finds none, it shows its setup screen. POINT TO YOUR GAME takes
  whatever you have: your installed copy's Mech3.exe (or A FOLDER INSTEAD, copied in),
  the disc or a disc image (.iso, or .cue with its .bin files, whose CD
  audio becomes the music), or the file you downloaded (.zip, .7z or .rar,
  even a zip inside a zip; nothing to unpack by hand). It says what it
  found, installs it into a folder of its own with a progress bar and
  Cancel, then goes on into the game. SEARCH AGAIN looks again, and for a
  disc in a drive.
- It names the data version it found. Version 1.0 plays as 1.2: the
  rebuild makes the 1.2 patch's changes itself as the data loads, without
  changing your files. Only data of another version (or a mod) is offered
  the official patch (APPLY THE 1.2 PATCH on the setup screen, or start once
  with  mw3.exe --patch "C:\path\to\the patch.zip").
- The movies play through the Indeo 5 codec in your own install, by the
  small helper mw3indeo.exe. If that cannot play them, mw3import.exe
  converts them once instead, with a progress window (about a minute). The
  game runs without movies if both fail.

The setup menu and updates
--------------------------
Shift + Alt + F1 opens the setup menu over any screen, a mission included,
and pauses the game until you leave it (Esc). GAME FILES shows the game
files in use (CHANGE picks others), UPDATES checks for a newer version,
REPORT A PROBLEM opens the report page, CHECK MY FILES checks the program
and game files, RESET SETTINGS puts every setting back to its default,
UPGRADES opens the Upgrades page and OPEN MY DATA FOLDER opens the folder
below.

The game checks for a new version once a day. When one is out, a small
notice in the corner says so, with the keys to press; the update backs up
your pilots and settings, replaces the game in place and starts it again.
UPDATES turns the daily check off.

From the command line
---------------------
The same install without the setup screen:

    mw3.exe --install-from D:\ --patch "C:\path\to\the 1.2 patch.zip"

copies the game from the disc (or a .iso, or a .cue with its .bin files)
into a folder of its own (in the settings folder below, or
--install-to "C:\Games\MechWarrior 3") and remembers it. --patch is
optional: the disc's 1.0 plays as 1.2 without it. From a .cue, its CD audio
becomes the music too.

Music
-----
The original played its music from the CD's audio tracks, which an install
does not have. With a disc image (a .cue and its .bin), this writes the
music where the game finds it:

    mw3import.exe --cue "C:\path\to\MechWarrior3.cue" --music-only

Or put your own rip in the saves folder's music\ folder as track02.ogg,
track03.ogg and so on (or .wav, .flac, .mp3), numbered as the CD's tracks.

Mods
----
A start from the main menu always plays the original game. Mods are turned
on inside the game, per campaign:

1. MODS on the main menu. Campaigns are at the left (the game's own first),
   your mods at the right.
2. IMPORT adds a mod: pick the file you downloaded.
3. Click a mod's box to turn it on for the campaign chosen at the left.
4. PLAY starts that campaign with its ticked mods. It has its own pilots
   and saved games; your main-menu pilots are never changed.

Importing a community mod (the weapons mods, map packs): download it, and
do NOT run its installer. The installer is made for the original game and
would overwrite that game's files. In the rebuild choose MODS, IMPORT and
pick the downloaded file itself (the installer .exe, a .zip, .7z or .rar, or
a file inside an unpacked folder): the rebuild reads the mod out of it
without running it. Then click its box for a campaign and PLAY.

If IMPORT says "N warnings", the mod has files the game cannot use as they
are; the rest is added, and INFO lists each warning. MISSIONS plays any one
mission of a campaign at once. Every button says what it does when the
mouse is over it.
In multiplayer every player needs the same mods.
How to make a mod: docs/modding.md in the project on GitHub.

Keys and options that differ from the original
-----------------------------------------------
- The game opens fullscreen at your desktop's resolution, widescreen
  included. Alt+Enter switches between fullscreen and a window.
- In a window, press and let go of Ctrl+Alt to free the mouse; click in the
  window to take it back (that click does not fire).
- The rebuild fixes some of the original's bugs (the list is CHANGES.md in
  the project on GitHub). The UPGRADES page in the options turns them off
  in five groups; to play exactly as the original did, turn all five off,
  or start with
      mw3.exe --original
  for one run. The fixes the game needs to run on a modern PC stay on.
- On a wide screen the menus use the whole width (WIDE MENUS on the
  UPGRADES page; off gives the original's 4:3 menus, centered).
- MULTIPLAYER on the main menu plays the original's network games over the
  internet or a local network; every player needs the same game and the
  same mods (its MODS tab), and 1.0 and 1.2 game files play together. Two
  players can't use one pilot name: change NET NAME on that screen.
- mw3.exe --windowed starts in a window (windowed=1 in mw3.cfg makes that
  the default).

Saves, settings and the log
---------------------------
Everything the game writes goes to:

    %APPDATA%\BattleTech\MechWarrior 3\

(paste that into Explorer's address bar). It holds mw3.cfg (the install
folder, windowed=), your pilots and saves, the settings, the converted
movies (video\) and music (music\), your mods (mods\) and mw3.log.
Uninstalling the rebuild keeps this folder, and installing a new version
keeps your pilots, saves, settings and mods. Your MechWarrior 3 install is
only read, never changed. Deleting this folder resets everything.

The portable zip (its name ends in -portable.zip) has a portable.txt beside
mw3.exe, which keeps all of this in user-data in the game's own folder
instead, with nothing in %APPDATA%. The first start copies in your pilots
and settings from the folder above, if there are any. Delete portable.txt to
use the folder above, or put one (any text file of that name) beside mw3.exe
in a copy from the usual zip to make it portable. The usual zip and the
Setup are not portable.

mw3.log is written new at every start; the start before it is kept as
mw3.old.log, so after a crash the crash's log is mw3.old.log if you have
started the game again since.

Known gaps
----------
- Resizing the window in the middle of a mission may put the HUD out of
  place (it has not been seen in testing; a report with your window size
  helps).
- Mech speed in shallow water and on hills is the original's.

Reporting a bug
---------------
Open an issue at https://github.com/telltaleatheist/mech3-re/issues
(REPORT A PROBLEM in the setup menu opens it).
Please include:
- what you did and what happened (a screenshot helps),
- the mission, and whether --original plays the same way,
- mw3.log from the folder above (mw3.old.log if you started again since).

Licenses
--------
The libraries this program uses and their licenses are listed in
THIRD-PARTY.txt; their own license files are in licenses\.
