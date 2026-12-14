MechWarrior 3 Rebuild for Linux (x86-64)
========================================

A fan rebuild of MechWarrior 3's program: the original game's logic,
rewritten to run natively on today's computers. A personal learning project: free, not sold, and not affiliated
with or endorsed by MicroProse, Microsoft or anyone who holds the
MechWarrior name.

It contains no part of the game: you need your own MechWarrior 3, on its
disc, as a disc image (.iso, or .cue with its .bin files) or a download of
one (.zip, .7z, .rar), or an installed copy (a Wine, Proton or Lutris copy
works).

Pirate's Moon has its own rebuild, and the BattleTech launcher can install
and start both; this AppImage is MechWarrior 3 on its own.

Running it
----------
Make the AppImage executable (chmod +x) and run it. It needs your
distribution's Vulkan driver. On the first start it looks for your
installed copy and offers what it finds (INSTALL copies it in, so your copy
can be deleted afterwards; clicking it picks other files); FIND THE GAME
takes whatever you have (the disc, a disc image, a download, or Mech3.exe in
an installed copy), installs it into a folder of its own and goes on into
the game. It converts the game's movies once.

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
your pilots and settings, replaces the AppImage in place and starts it
again. UPDATES turns the daily check off.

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

Importing a community mod (the weapons mods, map packs): download it. Its
installer is a Windows program made for the original game: do not run it
(not under Wine either; it would overwrite that game's files). Choose MODS,
IMPORT and pick the downloaded file itself (the installer .exe, a .zip, .7z
or .rar, or a file inside an unpacked folder): the rebuild reads the mod out
of it without running it. Then click its box for a campaign and PLAY.

If IMPORT says "N warnings", the mod has files the game cannot use as they
are; the rest is added, and INFO lists each warning. Every button says what
it does when the mouse is over it.
In multiplayer every player needs the same mods.

Your settings and saves
-----------------------
In ~/.local/share/BattleTech/MechWarrior 3/ : mw3.cfg, your pilots and
saves, the settings, the installed game, its music, the converted movies,
your mods and mw3.log (what the game reported while it ran; send it with a
bug report). Deleting the AppImage keeps them, and a new version keeps your pilots, saves, settings and mods.

Reporting a bug
---------------
Open an issue at https://github.com/telltaleatheist/mech3-re/issues (REPORT A
PROBLEM in the setup menu opens it) with what
you did and what happened, the mission, and mw3.log from the folder above.

Licenses
--------
The libraries this program uses and their licenses are listed in
THIRD-PARTY.txt beside this file; their own license files are in licenses/.
The AppImage's own start program, with libfuse (LGPL 2.1) in it:
licenses/appimage-runtime/NOTICE.txt.
