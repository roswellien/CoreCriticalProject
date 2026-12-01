# First milestone acceptance: run 1 (2026-12-01)

The first live run of the [first milestone](README.md#first-milestone)'s eight checks for
issue 739. It stopped after check 2 failed: Instant Action does not list a pack's mech without a
further step. Checks 3 to 8 were not run to a result: most need that step settled first, and the
run ended before checks 6 and 7, which do not, were finished. This
record says what was checked, how, and what is left for run 2.

## What was tested

- **Build:** runtime `v1.0.63-preview-28-g84e6bb13` and launcher 1.0.63-preview, both built
  unsigned from `develop` at 84e6bb13 with the repository's own packaging. The launcher ran from
  its build folder with its own `NativePreview` runtime, against the owner's real game folder,
  pack library and native profile.
- **Pack A, `marauder` 1.0.0:**
  - Gameplay: the mech row `mech=marauder tech=sphere mass=75 class=heavy model=marauder title=Marauder`, the
    definition converted from the schema 2 Marauder pack, and the stock Mad Cat's mechlib
    models and motions as its base model.
  - Visuals: the schema 2 pack's prepared HD model (its description calls it the MW5 model) at
    LOD 0 and LOD 1, and the skin `Gun Metal - Worn` as a per-LOD
    pair (contract 4 1.4).
  - Known gaps, not worked around: issue 744 (silhouette), 745 (sockets on HD bones: the stock
    Mad Cat firepoints are used), 746 (base skin label) and 747 (pack-tool skeleton check).
- **Pack B, `thor-b` 1.0.0:** a gameplay-only pack from the runtime's `--make-starter mech`
  (Thor B, 70 t, on the stock Thor model).
- **Library:** the two schema 2 Marauder packs, `com.corecritical.marauder` and
  `com.corecritical.marauder.gunmetal`, were unticked for the run. Settings, both packs and the
  native profile were backed up first and restored afterwards. Right after the restore, with no
  launcher running, the settings file, the profile, both schema 2 packs and the pack library's
  folder listing were compared with the backup by SHA-256 and matched. The state before the
  restore is kept beside the backup.
- **Not committed:** pack sources, archives, builds and logs stay local, because they hold
  donor media.

## Offline checks before the live run

- `tools/packs/check_pack.py` passes on both archives and both installed folders.
- `mw3 --check-mod` passes on both gameplay roots against the game folder.
- The content report from the built runtime (report 1.4), on a scratch library with both packs
  ticked for Instant Action and Multiplayer and `visuals.txt` listing `marauder`:
  - both Marauder model LODs and both `Gun Metal - Worn` skin LODs are used;
  - there is no `visual-skin-lod-fallback` and no problem.

## Results

| Check | Result | How it was checked |
| --- | --- | --- |
| 1. Installs from the launcher, no hand edits | **Pass** | See below. |
| 2. Listed in Instant Action and the Mech Lab with no further step | **Fail**, issue 761 | See below. |
| 3. HD model close up, at a distance, base model with HD off | Not run | Needs check 2 settled. |
| 4. Second mech pack on at the same time | Not run in a match | The game mounts both packs (check 2's log). |
| 5. Gun Metal skin listed and drawn | Not run | Needs check 2 settled. |
| 6. Stock campaign unchanged | Not run to a result | See below. |
| 7. Ticks agree both ways; visuals off or reorder changes drawing | Partly seen | See below. |
| 8. Uninstall leaves a saved pilot loadable | Not run | Needs a saved pilot in the Marauder. |

### Check 1: pass

Both archives were installed with **+ Install New Pack** in Mods & Packs. Each showed the
gameplay pack multiplayer notice and "Installed 1 of 1 asset pack(s)". Afterwards:
- `visuals.txt` held `pack=marauder`;
- the profile's `campaigns/ia/mods.txt` and `campaigns/mp/mods.txt` held both packs;
- the original campaign had no ticks.

### Check 2: fail (issue 761)

After PLAY, Instant Action's mech list had neither mech. The runtime log of that start has no
entry and skips the Marauder's visuals ("needs_gameplay root is not mounted").

The cause is the runtime's documented "a plain start is unmodded" rule (`modding.md`, playtest
W9). Instant Action only loads ticked packs after its own MODS screen's ACCEPT restarts the game
into the `ia` entry.

A hidden run with `--entry ia --entry-ia` mounted both packs:
- Marauder as mech 20, 75 t;
- Thor B as mech 21, 70 t;
- no visual skip warnings.

So the packs work once the entry is used. The failure is the extra step, which the milestone
rules out. An owner decision is needed in issue 761.

### Check 6: not run to a result

During the run both packs were ticked for the MechWarrior 3 campaign on the in-game MODS screen
and PLAY was pressed. The game restarted into the campaign with both packs mounted ("entry mw3
(MechWarrior 3): 2 mods"), reached the pilot screen, and CANCEL returned to MODS.

That shows the campaign mounts packs when they are ticked. The unmodded campaign was not played to
compare with stock.

### Check 7: partly seen

Launcher to game:
- Ticks the launcher wrote for Instant Action and Multiplayer were on disk.
- The in-game MODS screen lists only campaigns. It showed both packs unticked for MechWarrior 3,
  which matches the launcher.
- Instant Action's own MODS screen was not opened.

Game to launcher:
- Ticking in game wrote `campaigns/mw3/mods.txt`.
- The launcher's view of that tick was not checked.

The visuals half (turning visuals off or reordering them changes drawing) was not run.

## Other findings

- **Issue 762:** each time the game restarts itself, the launcher shows "Exit code: 93" as an
  error, and once its tabs stayed greyed out until it was restarted. Code 93 is the runtime's
  "started again" exit. During the run this looked like a crash; the game was still running.
- The new runtime's report lists the schema 2 packs, and their hidden `.rollback-*` copies, as
  "Not used by the game" with `manifest-unknown-field` or `manifest-invalid` errors. The launcher
  shows these on the schema 2 rows. This is how the schema 3 runtime reports older manifests, not
  something this run changed.
- **Driving the game:** remote input can't drive the in-game menus. The game holds the mouse in
  relative mode and ignores injected absolute moves, so run 2 needs someone at the keyboard, or
  scripted input (`--click-at`, `--mouse-at`).

## For run 2

1. Settle issue 761, then repeat check 2 on a fresh install.
2. Run checks 3 to 8 as the milestone states them. Use issue 762's fix or allow for its dialog.
3. Back up and restore the schema 2 Marauder packs and the profile as this run did.
