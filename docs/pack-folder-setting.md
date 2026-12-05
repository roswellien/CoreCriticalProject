# The pack folder setting

The launcher keeps installed asset packs in one folder, the pack folder. You can
choose where it is, for example on a larger drive. This page explains what the
setting holds, how to change it and what happens when the folder is missing.

## What lives in the pack folder

The setting is `PackFolder` in the launcher's `settings.json`. The pack folder holds:

- installed MechWarrior 3 packs, in `mods\<pack-id>`;
- the previous version of each updated pack (`mods\.rollback-<pack-id>`) and
  unfinished installs, which the launcher cleans up;
- the list of enabled pack visuals, `mods\visuals.txt`;
- other games' packs, in `games\<game-id>\mods`, once those games are supported.

The layout is the same as in older versions, so a `mods` folder copied from an
older installation works as it is.

Everything else stays in `%LOCALAPPDATA%\MW3Remaster`: settings, logs and game
sessions, caches, downloaded launcher and game updates, and gameplay entry ticks.

## The default

An empty setting means the old place: `%LOCALAPPDATA%\MW3Remaster\mods`.
Existing installations keep using it until you choose another folder.

The setup wizard's Optional packs step shows the pack folder. On a new
installation it suggests a `Packs` folder beside the suggested game folder:
`C:\Games\Core Critical\Packs`. When the launcher is installed in a
`Core Critical\Launcher` folder on any drive, it suggests `Packs` inside that
`Core Critical` folder instead. You can change it
there. The folder is created and saved only when setup finishes, before the
packs you selected are installed.

The wizard shows the folder read-only, with "Change this on the MODS & PACKS
tab.", when the current folder already holds an installed pack or when the
saved folder is missing.

## Changing the folder

On the MODS & PACKS tab, choose **Change Folder...** and pick a folder. The
launcher asks you to confirm, then:

- starts using the new folder, creating it if needed;
- uses any packs that are already in that folder;
- leaves the old folder and its packs untouched;
- switches off enabled packs that are not in the new folder.

The launcher does not move your packs yet. Moving them, and merging two
libraries, will come in a later change. Until then, to bring packs along, copy
the old `mods` folder into the new folder before you change the setting.

You cannot change the folder while the game is starting or running, or while
packs are installing. The launcher says so when you try, and the setup wizard
does not open during those times.

## Folder rules

The launcher refuses a folder that:

- is not a full path, such as `D:\Core Critical\Packs`;
- is not on a drive with a letter: a network share (`\\server\share`) or a device
  path (one that starts with `\\?\`, `\\.\` or `\??\`, with either kind of
  slash). The game can only load packs from a lettered drive;
- is longer than 100 characters;
- contains a link or junction;
- is the launcher's own folder or the game folder, or is inside either;
- is inside `%LOCALAPPDATA%\MW3Remaster` (the folder itself is allowed and
  means the old default);
- is inside the current pack folder, or contains it;
- cannot be written to;
- has a pack store the launcher cannot read, for example a `mods` entry that
  is a link, or a leftover `.rollback-<name>` folder whose name is not a pack
  ID.

A single damaged pack does not make a folder unusable: the launcher uses the
folder and names the packs it could not load.

When a change is refused or fails, the launcher keeps using the previous
folder. If that folder has gone missing in the meantime (an unplugged drive),
packs are off for the rest of the session and your saved pack selection is
kept. A session that started without packs stays without them until the
launcher is restarted or a folder change succeeds.

If the saved folder exists at startup but cannot be read, the launcher says
so, starts with packs off and keeps your saved pack selection.

The length limit exists because the game cannot open file paths of 260
characters or more. A 100-character folder leaves room for each pack's own
files; the longest pack file path seen so far is 121 characters.

## When the folder is missing

If the saved folder cannot be found when the launcher starts, for example
because its drive is not connected, the launcher asks what to do. Nothing is
created or saved before you choose:

- **Retry**: look again, for example after connecting the drive.
- **Choose another folder**: pick a folder; it is created and saved.
- **Use the default folder**: use the suggested `Packs` folder described above;
  it is created and saved.
- **Start without packs**: use no packs for this session.

Closing the window counts as **Start without packs**. In that session the tab
says the pack folder is not available, no packs are listed, and installing,
opening the mods folder and checking for pack updates are refused. The game
still starts, with stock content. Your list of enabled packs is kept, so it
comes back when the folder is available again. You can also choose a folder
with **Change Folder...**.

## Uninstalling

Uninstalling Core Critical removes the launcher's own files only. The pack
folder and its packs stay where they are.

## Going back to an older launcher

Older launchers ignore the setting and use `%LOCALAPPDATA%\MW3Remaster\mods`.
They show no packs if yours are in another folder. The packs are not lost: copy
the chosen folder's `mods` folder back to `%LOCALAPPDATA%\MW3Remaster\mods`.
