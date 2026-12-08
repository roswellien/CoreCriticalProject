# Pack skin acceptance: Hatamoto-Chi (2026-12-07)

Issue 928 checks [first-milestone check 5](README.md#first-milestone): a pack
skin is listed for the added mech and drawn. This record covers that check,
per-skin normals and the old gap 2; it does not rerun checks 1-4 or 6-8.

**Result: check 5 passed in the sandbox below.** The installed skin was listed,
selected and drawn, with its own normals at both LODs. Switching to primary
restored the mech's own texture and normal identities at both LODs. Gap 2 was
already fixed and required no production code change.

## Source, packs and isolation

The runtime and launcher installer were built from `749a0b345` in an isolated
worktree on branch `roswellien/feature/928-skin-acceptance`. The committed changes for this task
are documentation. All inputs, painted textures, archives, binaries, logs,
observation patches and screenshots remain under ignored `local/`.

| Pack | Archive SHA-256 |
| --- | --- |
| `corecritical-hatamoto-chi` 0.1.6, copied from the 806 worktree | `927e8576e6230d8ed95251ca161538010abe5e08476028eff48e7c67b8ff9ea6` |
| `corecritical-hatamoto-desert` 0.1.0, built here | `f9b805e47867b7c41fd564d1b2b9d9c82d8de4e80c2d49277126f5d02c6d8eae` |

The separate schema 3 skin pack follows README decision 9. Its dependency is
`corecritical-hatamoto-chi`; its target is `mech-model:hatamoto` and its display
name is `Desert Panels`. Keeping it separate preserves the accepted 0.1.6 mech
archive and exercises dressing another pack's content. Both LODs have explicit
texture and normal bindings, with the same paint and normal pixels at each LOD.
Their normal maps differ from the mech's maps. Window retains its original
paint and has no normal map.

The game install and template profile were copied into `local/install` and
`local/template` using the 806 sandbox approach. The actual launcher
`PackManager.InstallPack` API, through `local/packmanager-928`, installed both
archives into `local/installed-928/mods`. No launcher GUI click is claimed.
Installation logs are `local/install-{mech,skin}.log`. All 37 mech-pack members
and 5 skin-pack members match their installed files byte for byte
(`local/installed-identities.json`). Run profiles are separate under `local/runs`.
Neither the real game installation nor `%LOCALAPPDATA%\MW3Remaster` was used
as a write location. Other worktrees and unrelated game processes were left alone.

## Reproduce the paint and build

Commands below run from this worktree. Full command, exit and timing receipts
are retained beside each named log under `local/`.

Direct `export-template` from the 0.1.6 archive was refused because its stock-share
manifest needs `--native-runtime` and `--stock-root`, which the skin builder's
export command does not expose. `local/export-template.log` records the failure.
The supported explicit prepared-input route succeeded; the copied archive was
extracted into `local/hatamoto-pack` and its mesh/texture files supplied directly:

```powershell
python games/mw3/mod-tools/skin_builder.py export-template `
  --mesh0 local/hatamoto-pack/visuals/lod0.bwmesh `
  --textures0 local/hatamoto-pack/visuals/lod0.bwtex `
  --mesh1 local/hatamoto-pack/visuals/lod1.bwmesh `
  --textures1 local/hatamoto-pack/visuals/lod1.bwtex `
  --target mech-model:hatamoto --output local/desert-template
python local/paint_928.py
python games/mw3/mod-tools/skin_builder.py import `
  local/desert-template/skin-project.json --target mech-model:hatamoto `
  --output local/desert-import
python games/mw3/mod-tools/skin_builder.py build `
  local/desert-template/skin-project.json --target mech-model:hatamoto `
  --name "Desert Panels" --pack-id corecritical-hatamoto-desert `
  --version 0.1.0 --output local/desert-build
```

The local paint script sets the project's provider to `corecritical-hatamoto-chi`
so the builder writes the dependency. It retains the exported mesh/source hashes
and material sizes. Pillow colorizes the paint template's luminance to dark brown
and sand, adds a dark panel grid, and writes linear RGBA bevel normals beside the
Body, Variant and Weapons slots at both LODs. The original glass is preserved.
The exported UV overlays and original template hashes remain in the project;
`local/paint-receipt.json` pins the painted images. No input worktree was edited.
The builder's warning that issue 809 runtime support must be proven is retained;
a successful build is not itself live evidence.

## Live native method and normal identities

The clean Release executable is `local/native-build/mw3-production.exe`, SHA-256
`2b5aca718fe344f9a9bd10e7a065af0f27fad86b998f24d0ed778e0d1d889869`.
`local/build_928.py` adapts the 809 build helper to this worktree and its
`local/native-build` output (Clang 21.1.8, native Vulkan, package build, Ninja
one job). Exact configure/build arguments are in `local/build-commands.json`.

For repeatable hidden interaction and draw observations, `local/instrument_928.py`
temporarily instrumented this worktree's native source, built
`local/native-build/mw3-928-observed.exe`, and restored all five source files
byte for byte. The observed executable SHA-256 is
`d05a17085533a9b40bbe028e8a8580714780f24f03a19e87f3a659d27a56b3b2`;
the saved `local/observation-928.patch` SHA-256 is
`4784ddca9552bb2026837ee2a710d3fe7219b7e49fd8751390f5c55bedf8cb34`.
No observation code is delivered in Git.

The Lab harness creates a blank pilot through the normal CLI, opens actual
Instant Action and briefing screens, chooses the real Hatamoto stockpile row,
then selects the actual `LabSkinList` item. The mission harness loads live
native Instant Action `ia1w1` and builds a controlled Hatamoto subject through
the native build/place/skin APIs, 12 or 160 metres ahead of the stock player.
The mission subjects exercise skin application directly; this does not claim
a manual Lab-to-mission playthrough or persistence of the Lab's pilot selection.
Neither run is saved-scene replay or an original-binary hook.

Read-only observers at prepared draw submission record the asset, skin identity,
texture slot/hash and normal slot/hash/ownership. The renderer's own selection
logs and normal-map draw counts accompany them. The tests ran hidden at
1280x960 with `--cc-vulkan`, `--cc-geometry partial`, `--cc-lighting normal`
and `--cc-mech-normals ultra`, seed 1, 33 ms simulation frame intervals, no sound.
Hardware logs identify AMD Radeon RX 9070, Vulkan 1.4.359, driver 2.0.416.
Each capture started at a quiet native-process boundary; unrelated captures
and processes were not stopped.

The full-pixel FNV identities below come from the actual BWNRM2 payloads and
match the submitted draw logs (`local/normal-identities.json`). These are image
identities, not the archive SHA-256 values above. Both LODs use the same pixels
through separate explicit bindings:

| Normal slot | Desert Panels | Primary Worn enamel |
| --- | --- | --- |
| Body | `fb166e4ad135e125` | `8267fe9c4b999684` |
| Variant | `fb166e4ad135e125` | `ca3b1487df4a92a1` |
| Weapons | `50dec3bb0d81d025` | `6ea3cdc939fd701a` |

Window has no normal map in either appearance. Desert draws use catalog index
`-2` and `skin_normal=1`; the primary uses index `0` and model-owned normals
(`skin_normal=0`). Native rows remain Worn enamel at 0 and Desert Panels at 1.

## Live results and inspected screenshots

All cases below exited 0. Commands were `python local/run_928.py <case>`;
the exact expanded native command, controlled environment, owned PID, elapsed
time, executable/pack hashes and exit code are in each case directory.
`mw3.log` holds the runtime and observation output; `stdio.log` only records
the runtime's redirection notice. Each screenshot below was opened and inspected.
`local/live-summary.json` pins the screenshots and logs and records the matched
submission lines. No skin fallback or unavailable-skin warning occurred in these
live logs.

| Case under `local/runs/` | Observation and inspected `shot.png` |
| --- | --- |
| `lab-desert` | IA selected roster 20; the Lab found Hatamoto at stockpile row 8. Its actual skin list contained Worn enamel at row 0 and Desert Panels at row 1, index -2. `LabSkinList::select` selected Desert Panels. Screenshot shows its selector label, Hatamoto title and the brown panel-painted preview. LOD 0 submitted all three skin-owned normal identities. |
| `scene-close` | Live IA subject at 12 m. `mech_hatamoto.flt`, index -2, submitted Body/Variant/Weapons with the desert normals. Screenshot shows the clearly repainted close torso and weapons, with the simpler panel relief instead of the primary's worn relief. The cockpit obscures some lower geometry. |
| `scene-far` | Live IA subject at 160 m. `mech_hatamoto_1.flt`, index -2, submitted all three desert normal identities. Screenshot shows a complete distant brown silhouette. Individual panel-normal details are below useful pixel resolution here; normal selection is established by the submitted slot hashes. |
| `scene-close-return` | Desert first, then native skin application switched the same subject to primary at frame 180. Subsequent `mech_hatamoto.flt` submissions use index 0 and all three original normal hashes. Screenshot shows the olive Worn enamel finish and worn relief restored. |
| `scene-far-return` | The same switch at 160 m. Subsequent `mech_hatamoto_1.flt` submissions use index 0 and the original normal hashes. Screenshot shows the distant olive silhouette restored. |

For example, after `928 scene primary restored applied=1`, the far-return log
records `asset=mech_hatamoto_1.flt skin=0`, `normal_slot=Body`,
`normal_hash=8267fe9c4b999684`, `skin_normal=0`. Before the switch the same
asset records skin -2, Body hash `fb166e4ad135e125`, `skin_normal=1`.
Variant and Weapons make the corresponding transitions in the table above.

## Gap 2: already fixed

Commit `70b1785b0` (issue 645) replaced the mismatch and eight-skin assumption:

- `read_dfn`, `runtime/mw3-re/src/mech3/mech_reader.cpp`, calls the shared
  `for_each_model_skin` with `mech_model_name(dfn.index)`, not `mech_name`.
  It copies the first native skin's material entries and assigns the shared
  prepared identity. A definition with no base skin reports unavailability.
- `runtime/mw3-re/src/platform/prepared_skins.h` defines that helper. A matching
  catalog entry gets identity `-2 - catalog_index`, independent of the number
  of native skin rows. There is no `base_skin_count` restriction.
- `PreparedModels` in
  `runtime/mw3-re/src/frontend/core_critical/prepared_models.cpp` uses the same
  helper and model key. Its draw path chooses the selected skin's normals when
  present and otherwise the model's normals; primary index 0 resolves directly
  to the model appearance.
- The existing `check_prepared_models_surface_materials()` fixture in
  `runtime/mw3-re/src/frontend/core_critical/prepared_staging_checks.cpp` loads real
  definitions through `read_dfn`, applies their skins, and checks both drawn
  LOD payloads. It covers every stock model with 8 original skins and `thor_b`
  and `thor_c`, both `model=thor`, with 1, 3 and 9 original skins. A skin aimed
  at `thor_b` itself must not attach. This is already the focused regression
  coverage requested for gap 2; no runtime patch or duplicate test was needed.

## Focused checks

These passed against this worktree's source:

```powershell
python -m unittest discover -s games/mw3/mod-tools/tests -p test_skin_builder.py
python tools/packs/check_pack.py local/desert-build/source
python games/mw3/mod-tools/pack_checker.py `
  local/desert-build/packs/corecritical-hatamoto-desert-0.1.0.mw3pack
python tools/packs/check_pack.py local/hatamoto-pack `
  --native-runtime local/native-build/mw3-production.exe --stock-root local/install
python local/build_928.py mw3prepared_staging_checks
local/native-build/src/frontend/core_critical/mw3prepared_staging_checks.exe
python tools/style/check_style.py --fix --files docs/packs/README.md `
  docs/packs/acceptance-2026-12-07-skins.md
git diff --check
```

The skin-builder suite ran 28 tests. Both pack contract checks returned zero
errors; the mech check resolved its stock shares through the native runtime.
The full prepared-staging executable passed, including borrowed-model/original
skin-count coverage, both-LOD skin normals, inheritance, absent/invalid normals,
hash rejection and primary fallback. Expected negative-fixture warnings in
`local/prepared-staging.log` are test output, not live-run warnings.
`local/content-report.log`, produced by the clean runtime with the installed
library and sandbox profile, has zero problems and both skin LODs marked used.
The clean build also compiled `mw3tests`; its full suite was not run.

## Limits

`Desert Panels` has a unique display name in this acceptance library. A same-name
skin and an in-mission rebuild are not acceptance claims here. Issue 656 remains
the reference for that separate acceptance case. Current `mech_rebuild` already
prefers `selection_id` and `resolve_selection`, retaining name lookup only for
legacy skins without an identity; this run does not establish its live behavior.
No stock-mech skin bonus, save/reload, multiplayer, release packaging, update,
signing or distribution validation is claimed.
