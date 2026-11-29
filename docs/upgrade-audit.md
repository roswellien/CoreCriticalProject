# Upgrade audit: a player's data and old copies (2026-11-28)

The release gate: an upgrade never loses a save, never leaves one where the new
copy doesn't look, and leaves no old copy of ours behind. It never deletes a
folder that isn't ours. When in doubt, the data is kept. This covers
MechWarrior 3 (this repo); Pirate's Moon's is the same file on `pm`, with its
own differences. The kit's side is its DESIGN.md (Where a game lives, Existing
installs).

## 1. Where a player's own data has lived

**The user folder** is `SDL_GetPrefPath(org, "MechWarrior 3")`:

| Releases | Windows | Mac | Linux |
|---|---|---|---|
| v1.0 to v1.3.1 | `%APPDATA%\MicroProse\MechWarrior 3` | `~/Library/Application Support/MicroProse/MechWarrior 3` | `~/.local/share/MicroProse/MechWarrior 3` |
| v1.3.2 on | `...\BattleTech\MechWarrior 3` | `.../BattleTech/MechWarrior 3` | `.../BattleTech/MechWarrior 3` |

The Mac app was named "MechWarrior 3.app" in every release.

Anywhere the player moved the folder (DATA FOLDER), a pointer named
`data-folder.txt` in the usual place leads to it, and the moved folder carries
`mw3-data-folder.txt`.

What it holds:
- `pilots/` (saves and pilots)
- `mw3.cfg` (settings; `install=` names the game's files, `mod=` lines)
- `settings.reg` (the original's registry settings)
- `configs/` (saved controls)
- `keys`
- `mods/` and `campaigns/` (mods), `mod-merged`
- `music/` (ADD FROM MY DISC, or tracks the player drops in)
- `video/` (the converted movies)
- `zbd/`, `whats-new`, and the logs (`mw3.log`, `mw3launcher.log`, `update.log`)

**The original game's files:**
- Up to 1.8.2, the user folder's `install/`.
- From 1.8.3, `L/install` in the game's folder L (the kit's `game_location`).
- A player's own installed copy is read where it is and never written.

**The program:** see section 2. No release keeps player data beside the
program, except `install/`, `music/` and `video/` in a marked L from 1.8.3.

## 2. Install kinds and what this release does to each

| From | Where the new copy lands | Old copy of ours removed | Data carried |
|---|---|---|---|
| Setup, all users, `{autopf}\MechWarrior 3 Rebuild` (combined, or alone through 1.8.2) | `%ProgramFiles%\BattleTech\MechWarrior 3` (record stays HKLM) | yes: by the old install's own uninstaller ([Code], its files only; the folder only when empty) | the user folder isn't touched |
| Setup, a folder the player picked | the same folder | in place (same AppId) | as above |
| Setup, per-user (from 1.8.3 the default) | `%LOCALAPPDATA%\Programs\BattleTech\MechWarrior 3` | in place | as above |
| Silent Setup run by an older kit's update | in place (the old path restarts) | the next update moves it | as above |
| Windows zip | stays where it is (its folder is L when it holds only the package's files) | the folder update swaps it in place (`stay` kept) | as above |
| Mac app in /Applications or ~/Applications | moved once into `<root>/MechWarrior 3/` (`move_loose_mac_app_at_start`) | it's a rename: no second copy | as above |
| Mac app anywhere else | stays (the player's pick) | the update replaces the .app in place | as above |
| AppImage | stays; L is `~/BattleTech/MechWarrior 3` | `$APPIMAGE` is replaced in place | as above |
| A launcher-installed copy (2.x `games/<key>`) | stays in `games/<key>` (its folder is L) | the launcher updates it in place | as above |

For every kind, the data moves the same way:
- **User folder, MicroProse → BattleTech:** renamed once on the same disk. A
  pointer stays in the old place, so an older copy finds the same data, and
  saved paths are repointed (`family_move`; tests
  `data_folder_family_move_*`).
- **The user folder's `install/` → `L/install`:** renamed on the same disk.
  Across disks: copied, checked, then removed (`move_user_install`). It moves
  only when it's ours (`mw3-install.txt` or its manifest) and `mw3.cfg` names
  it. `install=` is repointed.

## 3. Gaps, and what was done

1. **Movies converted again, the old ones orphaned (new in 1.8.3).**
   - Once `install/` moves into a marked L, `media_dir` is L.
   - `movies_missing` and the importer look only in `L/video`, so every movie
     is converted again (a few minutes). The user folder's `video/`, a few
     hundred MB, is left behind.
   - `music/` is the same for ADD FROM MY DISC.
   - **Fix:** the same start moves `video/` and `music/` into L with the same
     move (rename, or copy-check-remove), only into a missing or empty
     folder. Otherwise both stay, read where they are. Each step is logged.
2. **All-users Setup: `video/` and `music/` in L can't be written by a
   player.**
   - Only `{app}\install` was users-modify.
   - **Fix:** `{app}\music` and `{app}\video` get the same `[Dirs]` entry
     (users-modify, kept on uninstall).
3. **Update backups missed the controls.**
   - The update backs up `pilots`, `settings.reg`, `mw3.cfg` and `keys`, but
     not `configs/`.
   - The update never writes the user folder, so this isn't a loss path, only
     a thinner backup.
   - **Fix:** `configs` is added.
   - Mods aren't backed up (they can be large). The update doesn't touch them.
4. **Not ours to delete:** a player's own unzip, an app dragged somewhere
   else, or a second AppImage they downloaded. The notes say so: "If you
   unpacked an earlier version yourself, you can delete that folder; your
   pilots and settings are in <user folder> and stay there."
5. **For the launcher (the hub), not this repo:**
   - The kit's design says the launcher moves its 2.x `games/<key>` copies
     into the family folder. This repo's launcher code has no such move.
   - A player who then installs MechWarrior 3's own package has two program
     copies. Their data is shared and safe.

## 4. Tests

Here (Mac, Linux):
- An upgrade from a 1.8.2 layout: a user folder with `install/`, `video/`,
  `music/`, `pilots/`, `mw3.cfg` with `install=`, and a mod.
- The new program started from a package-like L. Afterwards:
  - pilots, controls and the mod are read;
  - `install=` names `L/install`;
  - the movies aren't counted missing;
  - nothing is left in the user folder's `install/`, `video/` or `music/`.
- Breaks: no media move, which makes the movies count missing; a non-empty
  `L/video`, which leaves both.

Windows Setup kinds (all users from the 1.8.2 Setup, per-user, a picked
folder), on the PC through game_setup_cases: the old program files are gone,
pilots and `mw3.cfg` are read, and an ordinary user can write `L\video` and
`L\music`.
