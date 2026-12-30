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
   - **Fix:** the same start moves `video/` (our conversion output) into L
     with the same move (rename, or copy-check-remove), only into a missing or
     empty folder. Otherwise both stay, read where they are. Each step is
     logged.
   - **`music/` never moves.** The notes and issue replies (mw3-re #21) tell
     players to drop their own rips in the user folder's `music/`, so it can
     hold their files.
     - In play, tracks are found in both places, the user folder's first on a
       clash (the write dir before the mounts).
     - A disc install or ADD FROM MY DISC writes `L/music` only while no
       music is found anywhere, the user folder's included
       (`disc_music_dir`; `have_music` for ADD FROM MY DISC).
   - Test: `sdl_game_folder_takes_the_user_folders_install`. Breaks: music
     moved again; the disc guard removed.
2. **All-users Setup: `video/` and `music/` in L can't be written by a
   player.**
   - Only `{app}\install` was users-modify.
   - **Fix:** `{app}\music` and `{app}\video` get the same `[Dirs]` entry
     (users-modify; removed by uninstall only when empty).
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
5. **Removals of L.**
   - **Every Setup released, MW3 and PM:** `[UninstallDelete]` holds only
     `dirifempty {app}`, and Inno removes only the files it installed. So
     `install/`, `video/` and `music/` that the game wrote survive an
     uninstall, per-user and all-users alike. All-users makes the three in
     `[Dirs]` (users-modify), which uninstall removes only when empty: none
     is left behind empty, none is taken while it holds files.
     - `[InstallDelete]` names only shipped programs and shortcuts (`mw3pm.exe`,
       `mw1.exe`, `mw1data`, the old `.lnk` files).
   - **The folder update (`swap_in`):** moves the `stay` entries (`install`,
     `music`, `video`, the marks) into the new copy before the old one goes
     aside, and refuses a folder holding files it doesn't know.
   - **The Mac:** an update replaces only the `.app`, and the first-run move is
     a rename. Nothing removes L.
   - **The launcher's UNINSTALL of a copy it installed, an open gap:**
     `sdlfe::games::uninstall` renames `games/<key>` aside and runs
     `remove_all` on it. That folder is the copy's L, so from 1.8.3 it holds
     `install/`, `video/` and possibly the player's `music/`.
     - A plain UNINSTALL ("your game files are kept") would delete them.
     - What it needs: before the removal, `install/` (unless the player chose
       "with its game files"), `music/` always and `video/` move back into a
       folder that stays.
     - It's in the code being reworked for the launcher's `games/<key>` → L
       move, so it belongs to that item.
6. **For the launcher (the hub), not this repo:**
   - The kit's design says the launcher moves its 2.x `games/<key>` copies
     into the family folder. The move is in progress, under the same save
     rules (2026-11-28).
   - Until then, a player who also installs MechWarrior 3's own package has
     two program copies. Their data is shared and safe.

7. **The game's files left in an old default (found 2026-11-29, fixed).**
   - The path: an older kit's silent update installs the new Setup in place in
     the old default; the game's start moves its user folder's `install/` into
     that folder (its L then); the next update moves the program into the
     family folder. The old uninstaller removes only its own files, so
     `install/` (hundreds of MB), `video/` and the mark stayed in
     `Program Files\MechWarrior 3 Rebuild`, read there for good.
   - **Fix, the game:** when `install=` names `X/install`, X carries this
     game's mark, X isn't L and holds no program or uninstaller of ours, the
     start moves `X/install` and `X/video` into L by the kit's move (a checked
     copy into the Setup's `install\`, which keeps its rights), only into a
     missing or empty folder: L's `install/` holding files of its own keeps
     both, logged. `X/music` never moves. X's empty folders go, then its mark
     and X once nothing else is left.
   - **Fix, the Setup:** every run tidies the three old defaults the same way
     (`TidyOldDefaults`): a user can't remove an all-users folder, the next
     Setup run can.
   - Test: `sdl_game_folder_takes_an_earlier_game_folders_install` (Program
     Files and the user's Programs folder, a pilot planted; music kept; L's
     own `install/`; a program still there; another game's mark). Breaks:
     the folder never taken; the program check off.
   - **The Setup keeps X's mark while X holds anything** (`OnlyMarkLeft`, bt
     dev 2's cases 6 and 9): `RemoveOwnOld` deleted the mark from a folder it
     then couldn't remove, and neither the start nor `TidyOldDefault` would
     touch an unmarked folder.
8. **A move whose source could not all be removed (2026-11-29, fixed).**
   - On Windows a file held open, or one the user has no right to delete:
     the checked copy is in L, the kit says moved, and `install=` names L's
     copy at once (never the half-removed one). Before, nothing tried again:
     the leftover stayed for good beside the copy in L.
   - **Fix:** each such move is recorded in the user folder
     (`install-left-behind.txt`, `<left>\t<to>`) and retried at every start.
     A file goes only when its copy at `<to>` is the same (path, size and
     SHA-256); then the folders left empty, never a link nor through one.
     Anything else stays, said, and keeps the line. An earlier game folder
     goes once its leftovers have.
   - The record is a file anyone can edit, so no path in it is trusted: a
     line is acted on only for the user folder's `install/` or `video/`, or
     one inside an earlier game folder `left_game_folder` accepts, into L's of
     the same name. Any other line is said and dropped, nothing removed.
   - Test: `sdl_game_folder_retries_what_a_move_left_behind` (an immutable
     file stands in on the Mac; four starts: held, still held, released with
     a stranger file and a same-size different one kept, cleared; then
     untrusted lines naming folders that hold exactly L's files). Breaks: the
     trusted-line check off; SHA-256 reduced to size; the retry off.
   - **Never a folder into itself (review, 2026-11-29).** Were `<left>` and
     `<to>` one folder (a portable copy whose user folder is L, or the same
     folder spelled another way on a file system that ignores case), every
     file would match itself and the game files would go. A line whose two
     folders are one, or one inside the other, is dropped, nothing removed,
     and the clear refuses it too; so does every move of the settle step
     (the kit refuses one folder into itself and `from` inside a non-empty
     `to`, but would fill an empty `to` inside `from` and then remove `from`
     with it). Checked by the file system's identity at each level up, and by
     the canonical paths' names, case-insensitive on Windows and the Mac.
     Test: `sdl_game_folder_never_clears_or_moves_a_folder_into_itself` (the
     same folder, two spellings, L inside the user folder's `install/` for
     the record and for the move). Breaks: the clear's refusal off (three
     cases fail); the move guard off (the move case); the spelling handling
     off (the two spellings).
9. **A second user of an all-users install (2026-11-29, checked).** The
   first user's start filled L's `install/` and `video/`. The second user's
   has nothing to move, reads L's copy in place (the game folder's own comes
   first in the find), its converted movies from L, and imports nothing nor
   writes `install=` (`sdl_game_folder_second_user_reads_l_in_place`). An
   all-users Setup over an `install\` that already exists gives it
   `BUILTIN\Users (M)`, inherited by its files (bt dev 2, on the PC).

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
