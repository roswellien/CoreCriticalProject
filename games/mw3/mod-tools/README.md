# MW3 mod tools

Home for MechWarrior 3 modding tools built on the native recompilation (`MW34Recomp`).

| Component / Document | Status | Description |
| --- | --- | --- |
| [Map & mission editor](editor/) | **Working Slice (Phase 1/2)**, 2026-10-20 | Interactive 2D top-down map editor with selection, move, undo/redo, and isolated mod export |
| [Format Support Matrix](docs/format-support-matrix.md) | **Documented & Tested**, 2026-10-20 | Binary format specifications for ZBD, ZRD, GameZ, and explicit labeling of unresolved fields |
| [Map and mission editor plan](map-mission-editor-plan.md) | Architectural roadmap, 2026-10-17 | Long-term staged plan from viewer to full mission scripting and terrain sculpting |
| [Pack builder](pack_builder.py) | **Working**, 2026-11-27 | Turns a folder of authored content into a schema 3 `.mw3pack`; see [Build a pack](#build-a-pack) |
| [Pack checker](pack_checker.py) | **Working**, 2026-11-28 | Runs the contract 1 check, then shows the runtime's content report on the pack; see [Check a pack](#check-a-pack) |
| [Skin builder](skin_builder.py) | **CLI core** | Paint templates, validated PNG import, schema 3 skin builds and versioned updates; see [Paint a mech skin](#paint-a-mech-skin) |
| [Core Critical Mod Studio](../../../tools/core-critical-mod-studio/CoreCriticalModStudio.csproj) | **Export, installation and test orchestration** | WPF desktop app to create/open/save a mech project folder, import LOD 0/1 `.glb` or `.blend` models via [`studio_bridge.py`](studio_bridge.py), inspect objects in 3D, edit the four project fields, assign rigid bones per LOD, convert, export checked packs and install for an Instant Action test; see [Core Critical Mod Studio](#core-critical-mod-studio) |

## Quick Start: Launching the Editor

For a separate source-preview installation, follow
[Mod Tools setup](../../../docs/setup-mod-tools.md). `launchers\Setup Mod Tools.cmd` at the
package root selects your own game folder and creates an isolated
Python environment; Mech3AX v0.7.0-rc3 ships in the package under
`third-party/mech3ax`, so no converter download is needed. Preview geometry and
exported game-derived archives remain
local; see the setup guide for Studio's additional prerequisites.

Launch the editor using the launcher shortcut:
```cmd
launchers\Play MW3 - Mission Editor.cmd
```
or via Python directly:
```powershell
& ".venv-mod-tools/Scripts/python.exe" games/mw3/mod-tools/run_editor.py --operation c1 --mission c1m1
```

## Author mech emission

Open **Mech emission** from Mod Studio. For each LOD, load its prepared
`.bwmesh` and matching `.bwtex`. Choose a rigid batch, drag rectangles on its
texture, and set the brightness. Use **Place light** to pick a point on that
batch in the 3D view, then adjust its local position, color, radius, and
intensity. The **Glow** and **Light spill** switches let you inspect each
effect separately. The browser approximates the game's lighting and shows
spill for the selected batch.

To revise an existing effect, use **Import emission** with the matching
`.emission` file. **Export both LODs** saves a ZIP containing
`visuals/close.emission`, `visuals/distance.emission`, and the corresponding
entries for your `pack.json`. Copy the sidecars into the pack source and merge
the `emission` file reference into each existing LOD's `files` object.
The pack builder can regenerate file sizes and hashes. The game needs an
emission-capable launcher and runtime.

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

The source folder holds a `pack.json` plus the payload files. Omit generated
`provides`, sizes and hashes. `files` may also be omitted unless a payload needs a
format declaration: keep entries such as
`"files": {"ui/compass-frame.rgba": {"format": "MW3H-v1"}}` for HUD images.
The builder preserves declared formats; it does not infer them from image bytes,
filenames or HUD registries. Named HUD images without `format: MW3H-v1` are refused.
The builder writes the `files` table (every file's size and SHA-256), writes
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
`convert_mech_cockpit.py` converts the project's cockpit section into the HD cockpit
(BWMESH2, BWTEX1, marks) and the native `mech_<model>_hud.flt.json`, appends its
materials and images after the bases, and reports the definition's eye line
([cockpit reference](../../../docs/packs/mech-model-converter.md#cockpit)). It and
`build_mech_base.py` need a source checkout with NumPy and are not in the release zip yet.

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

## Paint a mech skin

The Python CLI is independent of Mech Studio's future UI. It uses the converter's
existing Pillow dependency and BWTEX1 writer. Inputs are read-only; each command
requires a fresh output directory and publishes it only after success.

```powershell
python games/mw3/mod-tools/skin_builder.py export-template my-mech.mw3pack --target mech-model:walker --output local/walker-paint
python games/mw3/mod-tools/skin_builder.py import local/walker-paint/skin-project.json --target mech-model:walker --output local/walker-import
python games/mw3/mod-tools/skin_builder.py build local/walker-paint/skin-project.json --target mech-model:walker --name "Blue Steel" --pack-id walker-blue --output local/walker-blue
python games/mw3/mod-tools/skin_builder.py list local/walker-blue/packs/walker-blue-1.0.0.mw3pack
python games/mw3/mod-tools/skin_builder.py update local/walker-paint/skin-project.json --pack local/walker-blue/packs/walker-blue-1.0.0.mw3pack --pack-source my-mech.mw3pack --target mech-model:walker --name "Blue Steel" --output local/walker-blue-v2
```

`export-template` accepts an archive, pack folder, or library folder containing
one model provider for the target. Ambiguous providers are refused. `--skin NAME`
exports an existing skin from that provider. For stock prepared HD resources,
omit the source and supply `--mesh0`, `--textures0`, `--mesh1`, `--textures1`.
The existing prepared reader supports BWMESH1 through BWMESH7, including BWMESH4.
The target is the base **model** name, which variants can share.

For packs that share stock files through `mod/zbd/mech-stock-shares.json`, supply
both `--native-runtime <native executable>` and `--stock-root <stock game folder>`.
These options are available on `export-template` (pack or library source), `list`,
`build` (with or without `--pack-source`) and `update`, including its optional
`--pack-source` provider. They reach the existing pack checker and builder so native
stock-share verification also runs on rebuilt packs. The stock installation is
read-only. Omitting either option refuses a stock-sharing archive or installed pack
and names both required options; packs without stock shares need neither. An
authoring folder without the builder-owned file table is not checked when it is
read, but `build` and `update` verify the pack they write.

```powershell
python games/mw3/mod-tools/skin_builder.py export-template corecritical-hatamoto-chi-0.1.6.mw3pack --target mech-model:hatamoto --native-runtime local/native-build/mw3-production.exe --stock-root "G:/Games/MW3/MechWarrior 3" --output local/hatamoto-paint
```

Paint `lod0-00.png`, etc., retaining their names. Each LOD exports every material,
its transparent `*-uv.png` overlay (primary UV tile), and a pinned source texture
in `skin-project.json`. Keep the source files: unchanged pixels preserve legacy
cache tags, giving byte-identical BWTEX1 on re-import. Paint images must be PNG,
RGB or fully opaque RGBA, at their original size; palette, grayscale and transparent
images are refused. LOD 0 must be complete. A missing LOD 1 image, or an untouched
exported LOD 1 when LOD 0 changed, is generated from the matching LOD 0 material
using LANCZOS on sRGB channel values at LOD 1's original dimensions. An explicitly
painted LOD 1 wins. Slot names that differ across LODs require their own images.

`import` writes both BWTEX1 files and a JSON report; `build` runs the same import
directly from the project. A build writes `source/pack.json`, the skin payload,
`packs/<id>-<version>.mw3pack`, and reports. The pack builder and checker both run.
A separate skin pack declares its model provider as a dependency (pack rule 9).
To add to the model's own pack, use `--pack-source <provider pack/folder>` instead
of `--pack-id`; the complete source copy preserves other content and bumps the
patch version. `--version` chooses a higher numeric version explicitly.

The default `--binding per-lod` writes LOD 0 and LOD 1 bindings. `--lod 0` or
`--lod 1` writes only that LOD and reports `visual-skin-lod-fallback`. `--binding both`
writes one binding without `lod`, and requires identical encoded textures and
normals for both LODs; otherwise use per-LOD bindings. Names are exact, case-sensitive,
1–64 printable ASCII characters without path separators, colons or surrounding
spaces. Duplicate names on the same target require `update`, which keeps the name,
bindings and file paths and reports before/after hashes and byte sizes. Existing
archives are preserved. Numeric major.minor.patch versions increase automatically;
`--version` can request a larger version. Shared payload paths are refused when
replacing them could change another binding.

Own-pack builds and updates verify both current model meshes against the project's
SHA-256 pins. A separate skin pack does not contain its provider's meshes: its
update requires `--pack-source <current provider pack/folder>` for the same check.
If either mesh changed, export a new template before building or updating.
Explicit stock projects have no pack provider to check.

Optional `lod0-00.normal.png` images use the same slot sizes and RGB/RGBA modes.
Their alpha is preserved, as in the existing normal writer. They carry linear
OpenGL Y+ normal channels; no colour conversion or Y
inversion occurs. Missing LOD 1 normals follow LOD 0 with nearest-neighbour
resampling. Missing maps leave that material unperturbed. Existing BWNRM writers
produce BWNRM2, or BWSNR2 when that is the provider model's format. Stock explicit
resources use BWNRM2. Reports mark all per-skin normals as needing issue 809 runtime
support; this tool does not prove they draw. An update preserves existing normal
bindings when no normal images are supplied and refuses adding a new normal role.
Surface-keyed BWSNR2 maps require normal PNGs when their albedo changes, so an
update cannot silently leave normal bindings keyed to the old paint.

Run the small authored-fixture suite (no game installation):

```powershell
python -m unittest discover -s games/mw3/mod-tools/tests -p test_skin_builder.py -v
```

The native stock-share integration test is skipped unless `MW3_STOCK_SHARE_RUNTIME`
names a built native executable. It uses authored stock fixtures, not an original
game installation. The CLI threading and missing-option checks run without it.

## Core Critical Mod Studio

Core Critical Mod Studio (`tools/core-critical-mod-studio/CoreCriticalModStudio.csproj`, WPF on
`net8.0-windows`) is the desktop front end for the mech mod tools. It opens, creates and saves a
mech project folder; imports LOD 0 and LOD 1 `.glb` or `.blend` sources through
[`studio_bridge.py`](studio_bridge.py); shows each LOD's meshes in a HelixToolkit.Wpf.SharpDX 3D
view with two-way selection between the viewport and object list; edits the four top-level project
fields and the per-LOD rigid bone mapping; converts, exports a checked complete pack, and installs it
for a native test with `--open-ia`.

A bare Blender file is not enough to build a complete mech. Rig fitting, vertex-group mapping,
controls/emitters/visibility, decoded controllers and native bases must already be supplied in the
project's complete source. These remain external steps; see the
[complete-source guide](../../../docs/packs/complete-mech-source.md) and
[converter reference](../../../docs/packs/mech-model-converter.md). `.blend` import requires your
own Blender 4.2 to 5.x, selected with **Set Blender…**. Export also requires valid saved launcher game
settings, the original MW3 installation, and a bundled MW3-RE runtime that supports the source.
Keep projects outside the application installation and original game folders.
In source mode, the application installation is the checkout, so projects must also stay outside it.

A mech project is a plain folder that also works with the command-line tools:

- `project.json` — version 1 converter project with two LOD entries
  ([`mech-model-project-v1.schema.json`](../../../docs/packs/schemas/mech-model-project-v1.schema.json)).
  Creating a new project copies the bundled [`templates/hatamoto-26t/`](templates/hatamoto-26t/)
  files into an empty folder (`project.example.json` becomes `project.json`).
- `source/mech-source.json` and `source/payload/` — complete mech source layout
  ([`complete-mech-source.md`](../../../docs/packs/complete-mech-source.md)).
- `studio.json` — app-only settings: the view (`camera`, `layout`) and the verified conversion
  `runs` described below, written on save; it never holds the Blender path.
- `build/` — app-written conversion outputs (`convert-<UTC timestamp>/`); pack build outputs come
  with the next PR.

### Saving keeps untouched bytes

Saving without edits leaves `project.json`, `source/mech-source.json` and
`source/payload/pack.json` byte-identical. Saving after edits replaces only the edited values:
untouched whitespace, property order, number spelling, string escaping, BOM and trailing bytes
stay as they were. Every save first refuses to overwrite a file that changed on disk since the
project was opened, then replaces each changed file atomically. A project in a read-only folder
opens and views normally; saving and converting report the write failure.

Import inspection writes its scratch to one owned directory below the system temp folder
(`%TEMP%\mod-studio-inspect-<id>` on Windows), never inside the project, and deletes it whether the
import succeeds or fails. Viewing therefore never creates a project `build/` folder.

### Project fields

The window edits the four top-level converter fields: `model`, `motion_donor`, `target_height`
and `donor_height`. `model` and `motion_donor` must match the schema identifier
`^[a-z][a-z0-9_]{0,14}$`; both heights must be positive finite numbers; `target_height` must be
0.5–2 times `donor_height`, the converter's own rule. Changing `motion_donor` changes only the
controller identity recorded in the conversion report: it does not refit the rig and does not
copy controller resources (see the [converter reference](../../../docs/packs/mech-model-converter.md)).

### Rigid bone mapping per LOD

For the selected object in the active LOD, the bone picker offers exactly this project's own
`rig.bones[].name` entries, so an authored extra bone is a valid choice; the converter's required
bone list stays in the converter. Assigning a bone writes `lods[n].parts[<object>].bone` for that
LOD only. An existing part keeps its `visibility`, and keeps its `groups` mapping too: groups are
replaced only when you confirm the replacement, which removes `groups` and writes `bone` in one
edit. Assigning a bone to an object with no part yet creates a bone-only part and says so, because
the converter requires `visibility`, which must still be hand-authored in `project.json`. The app
never infers visibility, controls, emitters or rig data.

### Convert

**Convert** saves the project first and stops if the save fails. It then runs the bridge command
below into a fresh `build/convert-<UTC timestamp>/` folder; an existing folder with that name is
refused. After a successful run the app verifies `report.json` — both LOD entries and the four
files `<model>-lod0.bwmesh`, `<model>-lod0.bwtex`, `<model>-lod1.bwmesh`, `<model>-lod1.bwtex`
against their reported SHA-256 hashes — and records the run in `studio.json` under `runs`, an
object keyed by the run's UTC timestamp with its directory, model and project hash. The newest
verified run is the selected one and is resolved again when the project is reopened. The app keeps
the newest three verified runs: pruning deletes only its own `build/convert-<timestamp>` folders
beyond those three, after re-verifying their reports, and never deletes other folders. A failed or
cancelled conversion keeps the previous runs. Conversion runs under a 12-minute deadline because
each of the two Blender exports can take up to 300 seconds.

```powershell
python -I games/mw3/mod-tools/studio_bridge.py convert --project <project.json> --output <fresh directory> [--blender <blender.exe>]
```

The bridge prints exactly one JSON object on stdout and exits 0 only on success:
`{"ok": true, "output": ..., "report": ...}` on success, `{"ok": false, "context": ..., "message": ...}`
on failure. It calls the converter's `convert()` directly and unwraps its wrapper errors, so
`context` names the field or object the failure is about, split from the message at the first `": "`.

### Converter errors select the named field or object

A failed conversion is routed by its context. One of the four field names shows the message inline
at that field's editor. `LOD <n>, object <name>` — also `LOD <n>, <name>`, with `, material …`,
`, corner <i>` or `, primitive <i>` suffixes — switches to that LOD and selects, scrolls to and
highlights the object. A bare object name marks every matching row and, when the name exists in
both LODs, says it is ambiguous. An unrecognized context stays visible in the status and details without
selecting a target.

### Export a checked complete pack

Save field and bone edits and convert before using **Export pack**. Export refuses unsaved edits;
it does not save the project or rewrite `studio.json`. It revalidates the newest successful
conversion report and artifact hashes. An externally edited complete source is read from disk
without a whole-project save.

Export copies the entire authored `source/` tree into a fresh
`build/pack-<UTC timestamp>/source/`. It reads that copy's `payload/pack.json` and maps the
converted model's LOD 0 and LOD 1 mesh and texture files to the matching model `visuals[]`
entries' `files.mesh` and `files.textures` paths. Other payload roles keep their authored bytes.
Invalid, aliased, linked or escaping paths and source changes during copying stop the export.
The authored source and previous builds remain unchanged on success or failure.

The bridge's `build-pack` command runs `complete_mech_builder.py`, including the runtime's
`--check-mech-source`, into the run's separate `output/` folder. `check-pack` then runs
`pack_checker.py` against the runtime and stock installation. A successful export records the
absolute `.mw3pack` path and its SHA-256; the archive must stay unchanged during checking.
Missing or malformed launcher settings, invalid stock files or a missing runtime stop the chain.
The saved game path may name the game directory or executable; Studio validates it and passes a
normalized stock directory. The runtime comes from the launcher's normal runtime discovery.
Writable storage must not overlap the stock installation.

Every pack run is retained, including failed and cancelled runs, for diagnosis. Remove an
unneeded `build/pack-<timestamp>/` folder manually when no export or install is using it. This
retention is separate from conversion's newest-three policy. Reopening the project requires a
fresh export before installation; a previous archive on disk is not automatically a checked run.

### Install and test

**Install & Test** uses the checked export from the current open session. It rechecks the archive
and verifies its SHA-256 before handing it to the launcher's normal pack installer. Studio reads
a detached launcher settings snapshot, resolves the default or custom library through the same
library rules as the launcher, and refuses unavailable storage, stock/storage overlaps, a running
game or a modular content profile before constructing the installer.

Installation uses the normal pack library transaction. Its usual effects are accepted: the new
visuals selection is appended and gameplay defaults can be installed. Studio displays the
installer's default-tick warnings. It does not rewrite the launcher's saved `ActivePacks` order
or settings file, and the authored source and stock game installation remain unchanged. Refresh
or restart an already-open launcher to list the installed pack.

After installation, Studio launches the native runtime with the existing active pack directories
plus the new pack and `--open-ia`. A launch failure leaves the pack installed and reports the
failure separately. Remove installed packs through the launcher's normal pack removal controls;
removing a retained build folder does not uninstall a pack.

Cancellation stops cancellable export/build/check work and keeps earlier successful runs.
Once installation starts, cancellation waits for its transaction to finish and stops before
launch; it does not terminate or independently roll back the installer. After launch, session
completion continues to be observed independently of UI cancellation, without killing the game.

Automated fixtures verify this orchestration and preservation boundary. They do not prove that
the Hatamoto model renders correctly or that the native game reaches Instant Action with the
pack active. For the attended check, import a fitted candidate, map both LODs, convert,
export and install. Record the result in Instant Action.

### The work folder

Mod Studio asks for a work folder the first time it starts. It makes `Mechs`, `Maps`, `Campaigns` and
`Content` in it, and changes nothing that is already there. After that, every new project only needs a
name, and Studio makes its folder in the matching one. **Choose another folder…** puts one project
somewhere else. **Skip** keeps the old way, where you choose a folder for each project. **File >
Settings…** changes the work folder later; your existing projects stay where they are.

The folder must be on a local NTFS drive, outside the launcher, its packs and the game. Studio warns
about OneDrive and about less than 5 GB of free space, but lets you use the folder.

### Campaigns

**File > New project > Campaign…** makes a campaign project: `campaign.json`, plus a `studio.json`
with `type: campaign`. A campaign is an ordered list of missions, and each mission is one that an
**installed** map pack provides. Adding a mission straight from a map project is not available yet;
export and install the map first.

- **Map changes:** a mission records its map pack's version and a fingerprint of the installed
  `pack.json`. When the installed map differs, **Check** names the mission, and **Accept map
  update** moves it to the installed copy. A missing map, mission or world build script is also named.
- **Export** writes a checked `.mw3pack` into `build/campaign-<UTC timestamp>/`. The pack holds only
  the campaign. It lists its map packs in `dependencies` and as `needs=` rows, so the game loads them
  first, and players must install them too.
- **The campaign ID** is the pack ID and the campaign file's name. Saved pilots are kept under it, so
  changing it starts new saves.
- **Saved, not used in game yet:** mission titles, briefing text, next missions, branch conditions,
  salvage and the pilot roster stay in the project and are not put in the pack.
- **Author and description** always go in `pack.json`. They go in the campaign file only when the
  runtime reports that it accepts them; otherwise Export says they were left out.
- **Install and play** installs through the launcher's pack installer, then starts the game at the
  campaign's pilot screen (`--entry <id>~<id> --entry-play`). Studio does not confirm that the game
  got there.

A mission is refused when two installed packs declare its world, because the game would use only one
of them. Loose mods in the player's own `mods` folder are not checked.

The commands behind these buttons are `campaign-maps`, `campaign-validate`, `campaign-build` and
`campaign-check` in [`studio_bridge.py`](studio_bridge.py). Automated checks use small placeholder
maps, so they prove the pack's contents and rules, not that a mission plays.

### Installer upgrades and recovery

Normal launcher builds include Mod Studio, shared Planner Python and the Mod Tools
with hash-checked Pillow. Before a full or launcher-only install, setup moves the
existing `ModStudio` and `Tools/ModTools` folders into a new
`Studio-backup-YYYYMMDD-HHMMSS-N` folder under the launcher installation.
This also happens when rolling back to a build made with `-IncludeModStudio:$false`.
Runtime-only updates leave these folders alone.

Close Studio first. Setup stops if it cannot move a folder. If the second move
fails, setup tries to put the first folder back. Check the reported backup path
before retrying. If installation stops later, the old files remain in the backup.
Setup logs the location. Upgrades and uninstall leave backups in place.

Keep projects outside the launcher folder. To recover an older project, copy its
entire project folder from the backup to a location outside the launcher and game
folders. Verify the copy before removing any backup.

### Run from source

Run from a repository checkout on Windows (source mode, requiring the .NET 8 SDK and Python 3.11+
on `PATH`):

```powershell
dotnet run --project tools/core-critical-mod-studio/CoreCriticalModStudio.csproj -c Release
```

In source mode, Mod Studio walks up from its executable directory to locate
`games/mw3/mod-tools/studio_bridge.py` and runs Python with `-I`. For `.blend` import, choose a
local Blender 4.2–5.x executable with **Set Blender…**: the path is stored per computer in
`%LOCALAPPDATA%\MW3Remaster\ModStudio\settings.json`, never in the project's `studio.json`
(a shared project could otherwise name any executable for import to run).

### Make a map

The **Map** section edits map projects, the same `project.json` that the browser map editor and
[`pack_builder.py`](pack_builder.py) use. Saving keeps every field that the Studio doesn't show.

1. **File > Set Mech3AX…** chooses a different Mech3AX folder, once per computer. The
   copy shipped with the Mod Tools (`third-party/mech3ax`) is used by default, so
   nothing needs to be set. The launcher must already know where your original game is.
2. **File > New project > Map…** starts a map on one of the game's base operations. **Map demo…**
   opens a copy of a small example. **Import map…** reads a file that the browser editor saved.
3. The first time you use a base, its ground is read from your game. That takes a few minutes. The
   result is kept on your computer, under the launcher's data folder, and is never part of a project.
4. Choose an object under **Place** and click the ground. Drag objects to move them, or type exact
   values under **Object**. The list marks each object that the game doesn't use yet, and why.
5. **Export > Check** lists what stops an export. **Export without these** leaves those objects out
   of the pack only; the project keeps them.
6. **Install and play** installs the pack and starts the game on your map. Studio then follows the
   game's log, and says that the map is running only when the log shows that it has loaded.

Three more tabs change the map itself:

- **Ground** raises, lowers, smooths, flattens and roughens the ground with a brush. Objects that
  stand on the ground move with it. After each stroke Studio checks the ground as the export would.
  Points that can't be exported are marked, and **Put these points back** removes them.
- **Light** sets the sun, sky, haze, fog and weather. A map without its own light keeps that of its
  base map. The map view shows the sun, its colour and the sky, but not fog, haze or rain.
- **Mission** lists the goals, the briefing text and the triggers. A goal's target is every enemy,
  a trigger or one object: select the object on the map and choose **Use selected**.

| Key | What it does |
|---|---|
| T, O, I | Top, 3D and isometric view |
| Tab | Switches between top and 3D while the map has the focus |
| F | Shows the selected objects |
| M | Shows or hides the mission map picture |
| [, ] | Makes the ground brush smaller or larger |
| Ctrl+D, Delete | Copies or deletes the selected objects |
| Esc | Stops placing or a brush stroke, or clears the selection |
| Ctrl+Z, Ctrl+Y | Undo and redo |

What the game uses is listed in one file,
[`editor/core/map_support.json`](editor/core/map_support.json). Studio's labels come from it.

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
