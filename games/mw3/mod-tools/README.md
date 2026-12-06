# MW3 mod tools

Home for MechWarrior 3 modding tools built on the native recompilation (`MW34Recomp`).

| Component / Document | Status | Description |
| --- | --- | --- |
| [Map & mission editor](editor/) | **Working Slice (Phase 1/2)**, 2026-10-20 | Interactive 2D top-down map editor with selection, move, undo/redo, and isolated mod export |
| [Format Support Matrix](docs/format-support-matrix.md) | **Documented & Tested**, 2026-10-20 | Binary format specifications for ZBD, ZRD, GameZ, and explicit labeling of unresolved fields |
| [Map and mission editor plan](map-mission-editor-plan.md) | Architectural roadmap, 2026-10-17 | Long-term staged plan from viewer to full mission scripting and terrain sculpting |
| [Pack builder](pack_builder.py) | **Working**, 2026-11-27 | Turns a folder of authored content into a schema 3 `.mw3pack`; see [Build a pack](#build-a-pack) |
| [Pack checker](pack_checker.py) | **Working**, 2026-11-28 | Runs the contract 1 check, then shows the runtime's content report on the pack; see [Check a pack](#check-a-pack) |

## Quick Start: Launching the Editor

For a separate source-preview installation, follow
[Mod Tools setup](../../../docs/setup-mod-tools.md). `launchers\Setup Mod Tools.cmd` at the
package root selects your own game and Mech3AX folders and creates an isolated
Python environment. Preview geometry and exported game-derived archives remain
local; see the setup guide for Studio's additional prerequisites.

Launch the editor using the launcher shortcut:
```cmd
launchers\Play MW3 - Mission Editor.cmd
```
or via Python directly:
```powershell
& ".venv-mod-tools/Scripts/python.exe" games/mw3/mod-tools/run_editor.py --operation c1 --mission c1m1
```

## Running the Automated Test Suite

The browser-based 3D Map Studio is an additional prototype, launched with
`launchers\Play MW3 - Visual Map Studio.cmd`. Its HTTP/export checks are in
`tests/test_studio_server.py`. Editing and export tests do not establish that a
custom mission plays correctly in the native game.

The preview's `editor/web/static/assets/game_assets_3d.json` contains extracted
original geometry and is local-only. Generate it from your own installation
with `editor/core/extract_assets_3d.py` after preparing the local archive tools;
it is intentionally excluded from the repository. The bundled browser renderer
is Three.js r128; its MIT license and exact upstream identities are in
`editor/web/static/js/THREE-LICENSE.txt` and `third-party.json`.

Run the full verification suite covering format round-trips, mission discovery, undo/redo, project serialization, and isolated mod export:
```powershell
& ".venv-mod-tools/Scripts/python.exe" games/mw3/mod-tools/tests/test_editor_slice.py
```

## Build a pack

`pack_builder.py` turns a folder of authored content into a schema version 3
`.mw3pack` archive, the form the launcher's `PackStorage.Install` reads:

```powershell
python games/mw3/mod-tools/pack_builder.py <source folder> [output folder]
```

The source folder holds a `pack.json` without `files` or `provides` plus the payload
files. The builder writes the `files` table (every file's size and SHA-256), writes
`provides` from what the pack contains (mech and weapon names from `mod.txt` rows,
campaign, map and mission names from their lines, skin names from `visuals`), runs the
contract 1 check (`tools/packs/check_pack.py`), and only then writes
`<id>-<version>.mw3pack` to the output folder (the current folder by default). The
source folder is never modified, the output file must not already exist, and a pack
that fails the check produces no archive — each problem is printed with its problem
code. The build is also refused, with no archive, when the source contains a symbolic
link or junction, or when the output folder is the source folder or a folder inside it.
Building the same source twice gives a byte-identical archive on any platform, so a
pack's hash is reproducible. The manifest's fields are contract 1 in
[docs/packs/contracts.md](../../../docs/packs/contracts.md), with example packs in
[tests/fixtures/packs/](../../../tests/fixtures/packs/).

## Check a pack

`pack_checker.py` tells a modder what the game would see in a pack, in one command:

```powershell
python games/mw3/mod-tools/pack_checker.py <pack folder or .mw3pack> [--runtime <mw3 executable>] [--install <game folder>]
```

It first runs the contract 1 check (`tools/packs/check_pack.py`, imported) and prints
each problem with its problem code. If that check fails it stops there with exit 1
and never asks the game. With `--runtime`, it puts the pack in a temporary pack
library and runs
`mw3 --content-report --install <game folder> --write-dir <temporary folder> --pack-library <temporary library>`
with a time limit, then prints the runtime's content report (contract 3,
[docs/packs/schemas/content-report-v1.schema.json](../../../docs/packs/schemas/content-report-v1.schema.json))
in plain words: what the pack adds by kind, which items are not used, and every
problem with its code, severity, message, and file and line when present, errors
before warnings. The tool never decides those things itself; it shows the runtime's
report, decoded strictly as UTF-8 and of which it reads at most a bounded amount —
more output than that, or a byte that is not UTF-8, is not a report it can read.
Anything that goes wrong while asking the runtime — no runtime found, a runtime that
could not be started or exited nonzero, a timeout, or an unreadable report (an unknown
first number in `report_version`, a missing required field, an unknown field, more
output than the checker reads, output that is not UTF-8) — is reported as "the
runtime's report could not be read" followed by the reason, with exit 2, never as a
clean pack. Exit codes: 0 no errors (warnings are allowed and counted in the last
line), 1 the pack has errors, 2 the check itself could not run. With no `--runtime`,
only the contract 1 check runs and the output says plainly that the game was not
asked.

For packs with explicit stock sharing, supply both runtime and installation:
these inputs also reach the native stock-share validation stage. The temporary
profile enables the pack's gameplay for Instant Action, matching fresh launcher
installation, so a new mech's own HD target can resolve. No player tick files
are edited. Runtime validation remains required for these packs.

For the complete Hatamoto authoring process and metadata-only template, see the
[draft new-mech chapter](../../../docs/packs/guide-new-mech-hatamoto.md).
`build_mech_base.py` exports the matching prepared LOD into an existing native
controller with full-RGB face paint and a stock-sized per-LOD triangle budget. It splits geometry
to respect the native shadow renderer's 1,024-vertex workspace. It does not
change controls or animation. `prepare_mech_normals.py` creates BWNRM2 from an
explicit material-to-map recipe, with separate per-map slope strength and
disabled-material bindings. Both require native admission and live validation.

The checker treats the pack as untrusted and the runtime you name as trusted: it is
your own `mw3` executable. A runtime that misbehaves — keeps writing until the time
limit, or leaves a child process running — is not something the checker defends
against.

A `.mw3pack` is unpacked into a temporary folder only after the whole archive is
accepted — no entry path may leave the folder, no entry may be a link, no two entry
names may repeat or clash when letter case is ignored (a file and a folder of the
same name included), the entry count and the total declared uncompressed size are
bounded, and no entry is copied past its declared size — and the temporary folder is
removed afterwards; the source is never modified. A pack folder is never modified
either, and a folder that is itself a link or junction, or whose paths clash when
letter case is ignored, is refused. The runtime is started through
one function (`run_content_report`) that the tests replace, so the test suite never
runs a real mw3 executable:

```powershell
python -m unittest discover -s games/mw3/mod-tools/tests -p "test_pack_checker.py"
```

## Ground rules for every mod tool

### Source maintenance map

| Component | Owns | Important boundary |
| --- | --- | --- |
| `editor/config.py` | Installation/tool paths and a writable cache root | The user's game directory is input, not workspace storage |
| `editor/core/formats.py` | Converter subprocesses and temporary ZIPs | Converter success does not prove unchanged round-trip identity |
| `editor/core/mission_loader.py` | Loaded scene and unedited extraction paths | Node indices belong to that exact source archive |
| `editor/core/project.py` | Serialized deltas and reversible commands | History, live objects and persisted deltas are separate state |
| `editor/ui/main_window.py` | Selection, commands and save/export orchestration | UI refresh must record the object actually changed |
| `editor/core/exporter.py` | Temporary edit copies and local export files | Output is incremental and game-derived; export does not grant distribution rights |
| `editor/core/map_pack.py` | Prototype overrides of an existing operation | Browser terrain/health/faction previews are not all applied to game data |
| `run_studio.py` | Loopback HTTP, export requests and process start | Host/Origin/body/path checks precede mutations; process start is not successful game loading |

Placements use the source world's coordinate units. Object `rot_y` is radians;
the inspector exposes `yaw_degrees`. Spawn headings are degrees. Transform
extraction uses row-major matrices acting on column vectors, with parent/local
composition; changing this convention changes placements even if a preview looks
plausible. The original node hierarchy/unknown fields remain relevant on export.

Keep these responsibilities separate when making repairs. The known undo/save,
failed-load, source-cache and export/run defects remain tracked in the
[code review](../../../docs/archive/code-provenance-review-2026-10-21.md); the comments
describe the current implementation and do not mark those defects fixed.

The browser's `editor/web/static/js/studio.js` has a different state model from
the desktop command history. `state.project` is JSON-compatible requested data;
`assetObjectMap` owns Three.js display groups keyed by `asset_id`. A mesh child
is not itself a project entity. Selection changes the inspector/transform gizmo;
placing or dragging changes project coordinates and refreshes the view.
`syncSceneAssets` updates transforms on existing groups; it is not a complete
geometry/material rebuild or GPU-resource disposer. The history fields in the
browser state do not implement complete undo/redo.

Optional extracted geometry loads asynchronously after viewport initialization.
Procedural shapes keep the preview usable while it loads or when the catalog is
absent. Preview Y coordinates snap to the browser terrain function; export still
uses the selected original operation terrain. `yaw_deg` crosses the JSON boundary
in degrees and is converted to radians only for Three.js display rotation.

Export posts the current project snapshot to `/api/export-pack`; launch posts
only its ID to `/api/launch-map`, which starts an existing exported launcher.
Launching does not implicitly export later edits. Server success means files
were written or a process was started, not that a mission loaded successfully.
Maintain the server's request/path validation alongside client-side UI changes.

- **Original game logic runs the mods.** Mods change game data that the
  recompiled MW3 engine already loads (missions, maps, objects, textures,
  lighting). They do not replace the game with a remake or a new engine.
- **The user's installation is never modified.** Tools read the user's own
  legally obtained game files and write mods to a separate folder. The native
  host loads a mod as an overlay at launch; removing the mod restores the
  original game exactly.
- **No original content is distributed.** Following [docs/legal.md](../../../docs/legal.md),
  tools, documentation and format descriptions are project-authored. Original
  files, extracted assets, and derived replacements are never committed or
  shipped. A shareable mod carries only its own authored content plus
  references to original assets by name and hash.
- **Every format change is round-trip tested.** Reading and then writing an
  unmodified file must reproduce it byte-for-byte before any editing is allowed.
- **Mod support stays optional.** With no mod loaded, the game must render and
  behave exactly as without mod support (same draw records and captures).

## Existing pieces that are already mod-like

- Per-map lighting presets: [`tools/remaster-launcher/sun-presets.json`](../../../tools/remaster-launcher/sun-presets.json)
  (sun, ambient, sky and haze per map).
- Replacement mech models and texture packs used by the Remaster launchers.
- The Big Lake private test instance pattern (separate game copy, pilot and
  registry per experiment).
