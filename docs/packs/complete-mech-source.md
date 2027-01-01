# Complete added mech source v1

Use `games/mw3/mod-tools/complete_mech_builder.py` to build a complete added mech.
Prepare its HD LOD pairs with the [mech model converter](mech-model-converter.md)
from rigid Blender or GLB art and a versioned conversion project.
The existing generic `pack_builder.py` retains its variant, visual-only and
historical input contracts. Generic archive acceptance does not establish mech
resource closure.

```powershell
python games/mw3/mod-tools/complete_mech_builder.py <source> <output> --native-runtime <mw3.exe> --stock-root <read-only-stock> [--local-mod-studio]
```

The source holds a build-only `mech-source.json` and `payload/pack.json`. The
payload is an ordinary schema 3 pack; only its contents enter the archive.
Recipes contain no game paths, donor directories, search rules or executable
steps. The builder validates a private snapshot on the output volume, checks
its hashes for changes, then packages that snapshot through the generic builder.
Links, reparse points, case collisions, output inside the source, unsafe paths,
unknown recipe versions/fields and existing output names refuse the build.
Refusal leaves no archive. Exact source bytes and declarations determine the
archive; no stock input is copied into staging or into the archive.

## Donor preparation

With the donor feature explicitly enabled for the Studio process, `studio_bridge.py
prepare-export --request <request.json> --runtime <machine-runtime> --install
<read-only-stock>` prepares a fresh project build run. A new donor project may use
`source: null`; an optional authored source remains read only. Preparation verifies
the accepted fit, registered HD conversion, saved loadout, marker state and input
digests. Missing native-base or gait components refuse by their module name.

The final edited definition and own effects enter the native inventory collector
before the recipe is written. Collection alone does not establish admission:
preparation then requires stock-share and complete-source checks against the same
runtime and stock. The source has six own motions, both native bases, both HD
LODs, explicit shares, all soil outcomes and licence text. Normal maps are optional.
An unselected own cockpit uses the exclusive stock HUD share and decoded eye/cage.
Selected own cockpit outputs append materials, merge the visual binding and update
the definition eye/cage; their intermediate reports remain outside payload.

`donor-provenance.json` stays beside `mech-source.json`. The artifact report records
roles and byte digests; a separate development preparation report supplies the
verified desktop intake contract. Neither report nor provenance asserts rights
acknowledgement or installation authority. Preparation creates no archive.

Studio verifies the complete artifact report, snapshots its independently selected
inputs, then stages the source into a fresh pack run with pinned file access and
atomic file writes. The existing build/check path receives that staged source and
the same explicit runtime/stock selection. A donor project cannot use ordinary
authored-source staging. Production donor archive creation requires an installed
rights acknowledgement provider; the feature opt-in alone cannot grant it.
Checked development archives retain the process-owned preparation evidence used
by the launcher's installation transaction. Copying reports or reopening an
archive does not recreate that evidence.

Project-root `markers.json` version 1 binds `fit_sha256` to the accepted fit report,
`loadout_sha256` to saved edits, and two ordered `lods` records to each converted
`mesh_sha256`. Each record has `lod` and `marks`, keyed by definition firepoint ID.
Each mark contains `confirmed`, `mount`, fitted donor-space `position` and nullable
source `socket` identity. Export requires every mark confirmed with matching mounts
and current digests. Only staged translations change; rotations and scale remain.
Headlights remain external to the pack.

The [recipe schema](schemas/mech-source-v1.schema.json) is closed. Required fields:

| Field | Meaning |
| --- | --- |
| `version` | Integer `1`. |
| `roster` | One new `mech=` roster in the payload's own `mod.txt`. |
| `model` | That row's new model identity, independently named from the roster. |
| `stock_services` | Exact common native `sound`, `effect`, `node` and `weapon` dependencies, plus explicit `model-animation` omissions, each with `name` and `source`. |
| `soils` | All eleven slots, independently for `sound` and footprint `effect`, each with `source: own`, `stock` or `absent`. |

The optional `omissions` array may name `narc_visual` and `chassis_voice`
once each. Use it to preserve a mech's gameplay when its source has no
chassis-specific visual for receiving a NARC beacon or spoken target name.
The checker refuses an omission if the definition supplies the NARC visual or
if the voice is authored, stock-shared, or registered under the model's stock
sound name. The NARC beacon's targeting logic, shared weapon effects and
other mech sounds retain their normal behavior.

`stock_services` describes existing common engine/world lookups; it creates no
aliases and cannot route a model-derived slot to a donor. Every declared service
must be traversed, and every required common dependency must be declared.
Optional native sounds may declare `source: absent` when the admitted stock
definition or WAV is unavailable. A `model-animation` omission uses
`source: absent` only for a native weapon's `FLYOUT.MODEL_ANIMATION`
when `FLYOUT.MODEL` supplies the tracer fallback. The checker requires the
tracer node and verifies that no admitted stock world defines that animation.
Stock animations that exist use the ordinary `effect` stock service.
Soil `stock` and `absent` refer exclusively to the native
`soil<CapitalizedSlot>` fallback. The native checker verifies the exact outcome,
including the stock sound groups and existing 1.0/1.2 footfall compatibility rule.
Footprint names use the native case-sensitive effect comparison; sound lookups
canonicalize owned overlay names to lowercase while preserving the native
case-sensitive stock sound comparison.

All model-derived stock reuse uses the existing
[mech-stock-shares v1 registry](contracts.md#explicit-mech-stock-sharing) inside
the payload gameplay root. The complete checker first calls the shipped native
stock-share checker. It additionally refuses own/shared ambiguity, missing slots,
incompatible motion channels and missing stock world nodes. This stricter builder
rule does not change v1 runtime own-resource precedence for generic packs.

Full closure constrains identifiers by their **expanded** native names. The
33-effect set limits a model to 15 ASCII bytes; the four icon names limit a
roster to 19. No reader truncates a name to make it fit. Native row, format and
path rules still apply.

## Native admission

`mw3.exe --check-mech-source <source> --install <stock>` runs before SDL/profile
startup. It reads only the supplied source and admitted stock, emits an inventory
and returns `mech-source-v1: valid` only on success. Older runtimes cannot approve
a build. JSON is bounded, duplicate keys are refused, and the existing native
readers interpret the resources; Python does not approximate their contents.

Admission checks:

- The actual definition and native mech row, native loadout mass/armor/equipment
  validation, weapon definitions, ammunition and weapon/firepoint assignments.
  Native weapon/effect readers supply their dependency names.
- Both `mod/zbd/mechlib/mech_<model>.flt.json` and `_1.flt.json`, their own
  `materials.json`, and `_hud.flt.json`. Conventional Muzzle Marker Studio paths
  remain directly editable. Definition text is `zbd/dfn_<roster>.zrd`; typed
  reader JSON is `zbd/reader/dfn_<roster>.zrd.json`. Supplying both is ambiguous.
- Native FLT topology, indices, finite transforms, Object3d classes, unique
  controls and real leg lengths. Each native model has at most 1,024 vertices
  and 1,024 normals, including unused entries, matching the draw and projected
  shadow workspaces. HD replacement does not bypass native shadow casting.
  Split dense base geometry into bounded drawable children under its existing
  controls; this requires no animation change. The constructor clones the library root's first
  child as the instance, and its first child as the distance render root; required
  controls must survive those actual subtrees. Parts follow the native hip,
  torso and arm/hand hierarchy. Thighs are children of `hip`, calves of their
  corresponding thighs, and both foot controls are direct children of `hip`,
  as in every stock controller (including Orion). The native solver reads and
  writes hip-frame foot targets; calf-parented feet cannot be driven correctly
  and are refused. Leg lengths are checked in the solver's rest frames.
  Both LODs must carry every definition/configuration firepoint beneath its owning part.
- Exactly two gameplay-dependent model bindings, LOD 0 and 1, using BWMESH4 and
  BWTEX1. Actual native payload readers validate indices/bindings; the shared
  prepared-mech solver validator checks required joints/references. Reference
  rest matrices must agree with the authored native controls at each LOD.
  Optional normals use the native normal reader.
- Six own gaits, including explicit definition `anim` overrides, native channel
  binding, quaternion/translation keys, moving root strides, transitions and
  native footfalls. Seven action slots must be own or explicitly stock-shared;
  both LODs must support their channels. Native collapse-left mirroring remains.
- All 33 name-derived effects, local compiled effect nodes, authored sound and
  animation references, eject/NARC canned effects (and jumpjets when equipped),
  chassis voice, four decoded icons,
  every soil outcome, the 24 common mech sounds and common world/stub/weapon
  dependencies. Stock effect nodes are checked against each admitted stock world.
- All payload files must have been traversed by admission. Opaque ZBD/ZIP banks,
  executable recipes and untraversed data refuse the build. License text is
  required. Authored overlays/effects cannot replace another mech's global names.

## Cockpit and eye

A complete mech has its own native cockpit, `mod/zbd/mechlib/mech_<model>_hud.flt.json`,
or borrows a stock one through a `cockpit` share with slot `hud`, for example
`{"mech":"x","kind":"cockpit","slot":"hud","stock":"mech_orion_hud"}`. Having
neither, or both, refuses the build. The definition's `hud` `cage` node must be in
whichever cockpit is used; a borrowed cockpit is checked from the admitted stock.

An own cockpit needs an explicit eye: the definition's `camera` → `attach` →
`desired_pos` (x y z), the key the game's camera reads. The build is refused when the
eye is missing, not finite, the game's default (0, 2, 0), or outside the cockpit's
model box grown by 0.25 units on each side. The box is the union of every cockpit
node's vertices in their world pose. It catches a forgotten or gross eye only; the
Mod Studio preview is the real check. A borrowed cockpit keeps the stock mech's eye,
so this rule does not apply to it.

Cockpit images follow the existing image rules: materials use own `<model>_` images,
and no payload image may replace a stock image such as the `cpit*` set. The payload may
also hold one HD `cockpit` visual on `mech-model:<model>`
([contract 4](contracts.md#cockpits)) beside its two model LODs.

[`convert_mech_cockpit.py`](mech-model-converter.md#cockpit) writes both cockpit layers
and reports the eye. An own native cockpit needs more than admission checks for the game
to use it fully: a `grill` node under the cage (the crack animation binds to it and is
dead without it), the nodes `crack01`-`03`, `ding01`-`03` and `hcrack01`-`03` (the HD
cockpit reads them every frame), crack and ding quads with a textured first material
(the HD decals use that picture; native image names hold at most 19 bytes), and for each
`cpit_ania`/`b`/`c` screen node a textured quad whose material no other polygon uses
(the screen animation changes that material). Every node needs its bounding box flags
(`bbox_model` with a model, `bbox_child` with a boxed child, `bbox_node` on either) or it
and its children never draw; see-through glass needs a texture with alpha, since a
Colored material's alpha is not drawn; and faces seen from the eye must be wound
counter-clockwise, as the renderer culls the others. The converter generates all of
these.

Motion JSON keeps the historical Mech3AX field order: named rotation fields
`x, y, z, w` are written in file order and read by the native sampler as
`w, x, y, z`. To serialize native WXYZ samples, assign them to JSON XYZW fields
in that order; identity is `{"x": 1, "y": 0, "z": 0, "w": 0}`. These field names
are a file-format contract, not conventional quaternion component names.

Owned names use `<model>_...`, with only the exact synthesized exceptions:
`mech_<model>` for voice, `icon_<roster>_red/green/yellow/grey` for icons, and
the eleven `<model><Soil>` names for step sounds and footprint effects. Overlay
sound names use their registry's lowercase spelling; effect soil suffixes keep
the native capitalization. Bare model prefixes do not establish ownership.
The stock `soil` and `icon` model namespaces are reserved. Only the four own-roster
icons may use `icon_` image names. Authored images, sounds, effects and motions
cannot collide with admitted stock names, including unused stock entries; image
collisions follow the native case-insensitive lookup. Gait `anim` overrides and
authored effect-node filenames (`zbd/anim/<model>_<name>.flt.json`) must also start
with `<model>_`.

Owned voice and step sounds must use the `mech` set. Authored effect sounds may
use `mech` or `common`, provided the set exists in stock `sounds.zrd`; these sets
load in every mission. Every named-overlay entry must be referenced by a checked
consumer. Merely listing a WAV or image does not make its media traversed, even
when another referenced entry uses the same file.

Complete v1 authors self-contained loose effect nodes and sequences. It visibly
refuses authored puffer lists, dynamic sound-node lists, procedural effect lists,
object connectors and procedural weapon effects that this complete checker cannot
qualify. Use supported self-contained effects or explicit v1 stock effect shares;
generic pack support for other formats remains unchanged. An intentionally empty
replacement effect is not a successful required-resource outcome.

## Authored fixture and acceptance boundary

[Bastion](../../tests/fixtures/complete-mech/README.md) is an MIT source fixture.
Its generator reads no game data. It authors the definition, configuration, native
LOD pair/cockpit, six gaits, footprint/eject/NARC effects, voice and default-step tones, four icons and
both prepared visuals. Seven Thor one-shots and 33 Thor death/limb/landing effects
are explicit stock shares. It packages no Thor geometry, definition, motion,
effect, sound or image bytes.

Builder/checker admission is separate from live acceptance. Hidden native runs
must establish IA and Mech Lab selection, HD off/on, actual LOD draw emission,
position and pose advancement, firing from the authored markers, a stock control
and multiplayer identity refusal with missing/different gameplay. Native hash and
lobby-unit checks are in-process evidence, not a two-machine network session.
The issue 808 Pass 2 implementation report retains the commands, hashes, mutations
and scratch installation evidence under ignored `local/`.

The archive/runtime contracts remain schema 3, BWMESH4/BWTEX1, named overlays v1
and stock sharing v1. The recipe is build-only. Assign the first supporting
release's `min_engine_version` before shipping; this development fixture is not a
release or merge approval.

`min_engine_version` follows the version policy in
[contracts.md](contracts.md#1-pack-manifest): `0.0.0` is the reserved development
value, accepted only by an explicit local Mod Studio context — `--local-mod-studio`
on `complete_mech_builder.py` and on the bridge's `build-pack`/`check-pack`, forwarded
to `tools/packs/check_pack.py` as `local_mod_studio=True` — and refused by the Python
pack tools by default for shared, imported and published archives, including a bare
manifest. The launcher's C# side enforces the same policy: `PackCheck`/`PackStorage`/
`PackManager` refuse `min-engine-version-reserved` on folders, archives and bare
manifests in ordinary validation (comparing version numbers, so `00.0.0` is reserved
too), ordinary installs, imports, downloads and updates refuse `0.0.0` with plain
guidance, and only `PackManager.InstallLocalModStudioDevelopmentAsync` installs a
reserved pack, bound to a strict launcher-owned receipt under
`<pack library>/.studio-development/` that the existing pack transaction keeps matching
the installed bytes (see the contracts.md rule). No field or file inside the source can
grant that context, and the context
relaxes no other check: native admission, stock-share resolution and every contract 1
rule still apply. `complete_mech_builder.py` does not read the engine-gates file:
release builds assign `min_engine_version` themselves. The per-feature first supporting
releases for the coming donor export are assigned by the release maintainer in
[tools/release/donor-import-engine-gates.json](../../tools/release/donor-import-engine-gates.json)
(schema
[donor-import-engine-gates-v1.schema.json](schemas/donor-import-engine-gates-v1.schema.json)),
compared by integer component; while a required gate such as `stock_shares_v1` or
`cockpit_visual_v1` is still null, that export's release mode is refused and only the
explicit local development path remains. `0.0.0` is never an assigned release.


The Studio preparation intake is available ahead of the donor preparation command.
It does not generate closure data or qualify a donor. A preparation adapter calls
`DevelopmentPreparation.ReadVerified` with the open, saved project, the report's
absolute path and SHA-256, the independently resolved launcher inputs, and the
complete input list that the adapter actually used. The donor feature guard must
be enabled in this Studio process. The report must live inside this project's
`build/` directory, beside the prepared `source/` tree, and have this closed v1
field set:

- `version`: `1`; `engine_mode`: `development`.
- `project_root`, `runtime_path`, `stock_root`: absolute identities matching the
  caller's project and launcher inputs. They never choose command-line paths.
- `source_files`: the exact prepared source inventory, including directories,
  keyed by safe relative paths with `/` separators.
- `input_files`: absolute file identities matching the adapter's independent input
  list plus the runtime, selected stock executable, and all present project
  documents (`project.json`, `studio.json`, `fit.json`, `loadout.json`, and
  `normal-maps.json`). The adapter must include every other file its preparation
  consumed, including stock resources and selected model/configuration inputs.

Each inventory entry has exactly `directory` (boolean), `bytes` (nonnegative
integer), and `sha256` (64 hexadecimal digits for files, empty for directories).
Directory entries have zero bytes and cannot appear in `input_files`. Source keys
use portable `/` separators; native separators are used only for filesystem access.
Hexadecimal digest casing is accepted either way and normalized for comparisons.
The report
is capped at 2 MiB, each table at 10,000 entries, and each inventory at the pack
size limit. Links, case collisions, unlisted source entries, stale bytes, changed
project documents and unsaved project edits refuse the preparation. These tables
are build-only evidence and never enter the pack payload.

`PackExports` copies that exact source into a fresh owned pack run, builds into
previously absent output, then checks the returned archive with its SHA-256 and
preparation revalidated. Only that successful call creates process-owned checked
export evidence. It binds the archive path and digest, staged source, report path
and digest, current input hashes and owning export instance. A bare development
boolean, a copied archive, a report assertion, or a cloned/reopened export cannot
supply it. Public bridge calls carrying only the development boolean refuse.

Install & Test revalidates this evidence immediately before its development check
and immediately before the real installer call, with the archive held against
writes. A report/source/input/runtime change requires preparing and exporting
again. `ExportRun.PreparationReportPath` and `PreparationReportSha256` expose the
bound report identity for diagnostics; the launcher receipt retains the matching
preparation directory. The ordinary authored-source export and ordinary archive
install APIs keep their existing behavior. Donor preparation and UI orchestration
remain separate integration work.
