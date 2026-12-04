# Complete mech resource closure: issue 808 design and implementation

Pass 2 adds the [complete-mech source v1 builder](complete-mech-source.md), native
closure admission and the project-authored MIT Bastion fixture. It uses the
existing stock-sharing v1 semantics; the recipe is build-only and does not add a
runtime alias format. Generic builds retain their earlier scope. The complete
source contract documents supported paths, strict refusal rules, explicit common
services/soil outcomes and the separation between admission and live acceptance.
Evidence and coordinator-review handoff are retained in the issue 808 local report.

The following proposal is the historical Pass 1 design, inspected on 2026-12-04 at
`c4e32bdb`, including the issue 805 motion fallback and issue 807 named overlays.
That pass changed no runtime or supported source format. Its observations and
acceptance gates explain the implementation boundary; current authoring rules are
in the v1 contract linked above.

Issue 814 now implements the separate
[mech stock sharing v1 contract](contracts.md#explicit-mech-stock-sharing) for
synthesized motion, effect, voice and icon slots. The observations below describe
the inspected baseline. Pass 2 implements the supported complete-source contract
and records live fixture acceptance separately in the local report.

## Why stop here

The generic pack builder can currently produce a valid archive containing a new
`mech=` row and **none** of its definition, models, motions, effects, sounds,
icons or HD visuals. Its contract check is not a complete-mech check. A successful
archive build or launcher install cannot establish this closure.

The requested explicit sharing also needs runtime behavior beyond a builder:

- `load_gait` in `mech_data.cpp` honors a definition's named `anim` override.
  `load_action_motion` instead synthesizes `<model>_<action>`; it has no equivalent
  override for the seven distinct one-shot motions.
- `load_effects` synthesizes the model's death, part and landing names.
  A build-only declaration saying "share thor_destroy" does not change that
  lookup. Cloning a stock compiled definition into the output would defeat the
  no-hidden-copies requirement.
- The model voice is synthesized as `mech_<model>`. Roster icon names are also
  derived. Named overlays v1 require a media file **inside the declaring root**;
  they provide no stock-name alias. Referencing an absent local file is an error,
  not a sharing declaration.
- `model=thor` shares the whole stock model identity. It is useful for a variant,
  but does not supply independently selectable resources for a new authored rig
  with its own model identity.

Implementing this as one incidental checker change would leave the declaration
and runtime disagreeing. The stop boundary is the new sharing contract across
several readers, followed by a checker using those exact semantics and a real
donor-free fixture. None of those stages is waived by this note.

**Proposed prerequisite issue title:**
**Native mech resources: support explicit stock sharing for synthesized lookups**.
Keep the complete builder and donor-free acceptance in issue 808; do not replace
it with a second issue claiming the same work is finished.

## Existing compiled-effect route

Do not solve this by copying six whole `anim.zbd` banks. The current runtime
already compiles individual effect JSON and merges it with the world's selected
compiled bank. `anim_read_zbd` calls `load_mod_node_files`, `mod_def_files`,
`def_nodes_found` and `with_defs` before reading the resulting animation data.
World-specific `zbd/<world>/anim/*.json` precedes world-independent
`zbd/anim/*.json`. A matching `.flt.json` node file carries its own materials.
Missing referenced nodes cause a diagnostic and exclusion of the def.

These are the existing routes in
[`anim_defs.cpp`](../../runtime/mw3-re/src/upgrades/mods/anim_defs.cpp) and
[`zeff_anim_init.cpp`](../../runtime/mw3-re/src/gamez/zeffect/zeff_anim_init.cpp),
documented in [Animations a def at a time](../../runtime/mw3-re/docs/modding.md#animations-a-def-at-a-time-design-2026-11-09-step-1-built-2026-11-10).
Their availability in source is not live proof that an authored mech's effects
bind in every world. The older phase-0 report's copied full banks are private
experimental inputs, not a required pack source or an export recipe.

## Proposed authoring boundary

Use a dedicated complete-mech entry point alongside the existing generic
builder/checker. Keep existing variant, visual-only and historical pack inputs
working; they must not suddenly require a complete-mech recipe.

An authoring folder should contain a build-only, versioned JSON recipe and a
`payload/` folder holding the ordinary schema 3 source pack. The recipe names
the roster and model identities separately. Conventional payload paths should
remain usable directly by Muzzle Marker Studio:

```text
source/
  mech-source.json                 proposed build recipe, not executable
  payload/
    pack.json
    LICENSE.txt                   authored contributions and media notices
    mod/
      mod.txt
      zbd/
        dfn_<roster>.zrd           text, or supported reader JSON instead
        mechlib/
          materials.json
          mech_<model>.flt.json
          mech_<model>_1.flt.json
          mech_<model>_hud.flt.json
        motion/<motion>.json
        anim/<effect>.json
        anim/<node>.flt.json       includes its own materials
        named-overlays.json
      audio/<voice>.wav
      icons/<colour>.zimg
    visuals/
      close.bwmesh                BWMESH4
      distant.bwmesh              BWMESH4
      colour.bwtex                BWTEX1
```

The recipe should declare exact stock resource names by kind and use, for
example `motions.fallf -> stock thor_fallf`, rather than a donor folder or
"copy all Thor dependencies". Own resources are read only from `payload/`.
Source recipes must never contain a game-install search path. A separately
supplied read-only install may validate stock declarations; it is never an
export source. Reject unresolved declarations rather than guessing a donor.

The builder should emit only authored payload files plus bounded runtime alias
data derived from the explicit sharing declarations. The alias data belongs
under the gameplay root, separate from the existing closed named-overlays v1
schema. It needs a documented version, runtime support check and compatibility
version before packs using it can be shipped. Do not silently add an unsupported
field to `pack.json`, `mod.txt` or `named-overlays.json`.

## Proposed runtime sharing rules

Scope each mapping to a declared added mech, resource kind and lookup slot.
Preserve stock lookups and other mechs; never install a global alias replacing a
stock name. Establish the lookup helper once and use it from both runtime loading
and complete-mech validation.

- Define `stock` precisely: resolve the named resource from the admitted stock
  source, without borrowing another gameplay pack's replacement. If ordinary
  mounted-resource sharing is also needed, give it a distinct declaration.
- Permit one exact target, not alias chains, wildcards, folder scans or automatic
  copies. Bound text, depth, records and identifier lengths before allocation.
  Apply each native format's actual name limits, including effect names of at
  most 31 bytes; the manifest's model grammar alone is insufficient.
- Reject unknown versions, unknown slots, duplicate keys, invalid paths, missing
  targets and own/shared ambiguity with the roster, slot and offending name.
  Invalid required resources must visibly refuse the mech. A non-null dummy
  handle or an empty replacement effect is not validation.
- Distinguish an optional resource that is intentionally absent from a missing
  required resource. The stock soil omissions below need exact declarations and
  diagnostics; a blanket `allow_missing` is not a complete-mech check.
- Use existing lifecycle ownership. Do not transfer stock sound buffers, image
  palettes or animation definitions to a pack that could free them. Remount and
  world changes must retire mappings and caches at their existing boundaries.
- Include behavior-affecting mappings in canonical multiplayer hashing. Preserve
  the current exclusion of cosmetic image/WAV payload bytes and visual bindings.
  Test both a peer lacking the pack and peers using different mappings.

Shared motions must fit the authored rig's motion channels and rest geometry;
successful name resolution alone proves neither compatibility nor gait fidelity.
Shared effect targets also require their referenced nodes in every supported
world. Reuse must be deliberate and visible in the closure report.

For a fully name-derived effect set, `_landing_effects` and `_lthigh_mdestroy`
each consume 16 of the compiled name's 31 bytes: an otherwise valid long model
identifier can therefore overflow the effect format. Validate the expanded name
for each slot; do not truncate it or silently collide with another identity.

## Closure to validate

Here `R` is the roster name and `M` the model name. This expands the dynamic
inventory from issues 800 and 805. Counts overlap lookup families and are not a
fixed file count; definitions can add further references.

| Family | Exact obligation | Current route; work still needed |
| --- | --- | --- |
| Identity/definition | `mod.txt` row for R, tech/mass/class, `dfn_R.zrd`, matching model M and usable loadout | Existing row/reader loaders; complete-mech checker must parse actual contents, not just filenames. |
| Base and cockpit | `mech_M.flt.json`, `mech_M_1.flt.json`, `mech_M_hud.flt.json`, materials and definition's cage name | Existing loose mechlib readers; validate topology, indices, finite transforms, texture references and cage agreement. No donor archive in output. |
| Rig and firepoints | Required part/control nodes, supported parent hierarchy and unambiguous names at both LODs; every definition/config weapon firepoint belongs to a real part | Derive requirements from the native builders/readers. Reject missing, duplicate or wrong-parent controls and markers, invalid part IDs, incompatible motion channels and unusable weapon assignments. |
| HD visuals | Two `model` bindings for `mech-model:M`, `needs_gameplay: true`, LOD 0 and 1; BWMESH4 and matching BWTEX1, optional normals | Use actual prepared readers and skeleton matching, including both LODs' part/material/texture indices and finite bounds. Declaration validation is insufficient. Per-skin normal support is separate. |
| Gaits | `M_stand`, `M_step`, `M_walk`, `M_trot`, `M_run`, `M_limp`, or the definition's explicit `anim` names | Existing per-gait names; validate motion format, channels, transitions and footfall data, not an empty placeholder. Limps are mirrored by the runtime. |
| Actions | `M_fallf`, `M_fallb`, `M_landf`, `M_landb`, `M_getupf`, `M_getupb`, `M_collapser` | Own motion JSON already possible; explicit stock sharing needs the proposed runtime mapping. Left collapse mirrors right; current collapse fallback is fallb. `_limpb` in the audit copy is not an additional loader requirement. |
| Voice | `mech_M` | Own WAV through named overlays exists; exact stock sharing still needs a runtime route. |
| Soil sounds | `MDefault`, `MWater`, `MGrass`, `MDirt`, `MMud`, `MConcrete`, `MSnow`, `MMech`, `MLava`, `MSilt`, `MNoslip`, each falling back independently to `soil<Suffix>` | Existing fallback; named overlays use canonical lowercase names. Check runtime name comparison, not case-sensitive Python matching against these synthesized spellings. |
| Footprints | The same eleven names, independently from sound, with `soil<Suffix>` fallback | Compile own defs/nodes or explicitly share the existing fallback. Stock lacks some outcomes; see below. |
| Death effects | `M_disable`, `M_destroy`, `M_fwd_disable`, `M_back_disable`, `M_mdisable`, `M_mdestroy`, `M_fwd_mdisable`, `M_back_mdisable` | Eight definitions covering campaign and IA/MP; validate compiled definitions and all referenced nodes. Sharing needs a runtime mapping. |
| Part effects | For each `lthigh`, `rthigh`, `larm`, `rarm`: `M_<part>_{destroy,detach,stub,mdestroy,mdetach,mstub}` | Twenty-four definitions; both game modes and world dependencies. Same compiled-def route, same sharing gap. |
| Landing | `M_landing_effects` | One definition; with death/part effects, 33 model-derived definitions total. |
| Icons | `icon_R_red`, `icon_R_green`, `icon_R_yellow`, `icon_R_grey` | Own native image records via named overlays exist; individual stock-name sharing needs a runtime route. Validate all four native records and declared media. |
| Other references | Canned eject/jumpjet/narc effects and nodes, stub nodes, weapon/equipment effects and sounds, material paint/damage textures, HUD references, global mech sounds | Traverse the definition and effect references using native readers. List every own/shared dependency; do not blindly rename the donor's strings or assume this table exhausts arbitrary authored references. |

The audited stock baseline has soil sounds for Default, Water, Grass, Dirt,
Mud, Concrete and Snow, and footprints for Grass, Dirt, Mud, Concrete and Snow.
Mech/Lava/Silt/Noslip have neither in that baseline. Do not turn these omissions
into fabricated success. A declaration preserving an optional stock omission
must state the exact kind/name and be reported as intentionally absent; a fixture
may instead author an outcome. Recheck against the admitted installation.

The 24 generic mech/engine/servo/warning/radar sounds and shared names such as
`mech_splash`, `nuke_splash`, `cpit_effects_explosion`, stub meshes, canned effects,
weapon sounds and damage textures are additional dependencies. A donor-free pack
may explicitly use admitted stock services; it must not contain copied stock
definitions, rigs, media or composed banks.

The native part slots are `hip`, `torso`, `head`, `larm`, `rarm`, `lhand`,
`rhand`, `lthigh`, `rthigh`, `lcalf`, `rcalf`, `lfoot` and `rfoot`.
[`mech_part_build.cpp`](../../runtime/mw3-re/src/mech3/mech_part_build.cpp)
searches both trees and only an Object3d node supplies a part's transforms.
Thus a spelling-only node inventory cannot prove a usable rig. Check the node
class and hierarchy as well as the markers' names; optional toes, shadows and
`butt` jumpjet nodes need feature-specific requirements rather than a blanket
requirement for every mech.

## Checker and evidence gates

1. Validate the source paths and declarations before any file copy. Reuse the
   existing builder's link/reparse, case-collision and exclusive-output protections.
   Check closure before the final archive is written; failed validation leaves no
   archive. Hash the exact inputs so a stale native check cannot approve new files.
2. Extend existing native readers/check paths for the named missing check:
   complete dependency resolution, rig/firepoint agreement at both LODs and
   compiled effect/node resolution. Do not maintain a second approximate Python
   parser that can disagree with gameplay. Format validation runs without media
   from a game install; exact stock-resolution validation requires admitted input
   and must say when it was not run. A pack using stock resources cannot earn a
   full closure pass from an unresolved declaration alone.
3. Extend existing pack-builder/checker tests. Show red results for missing and
   mismatched identities, each resource family, broken formats, unresolved stock
   targets, alias cycles/duplicates, path escapes, both-LOD control/firepoint errors
   and incompatible prepared bindings. Assert no output on refusal and no stock
   bytes in output. Keep generic pack fixtures' existing scope unchanged.
4. Commit a small MIT fixture **source**, with independently authored geometry,
   hierarchy/rest pose, definition/config, motions, effect defs/nodes, WAV and four
   icons. Use authored LOD 0/1 mesh and texture data, with provenance for every
   source. Build output stays ignored. Keep any source-generation recipe outside
   the data-only archive. A copied stock definition or extracted rig disqualifies
   the fixture even if its HD mesh consists of boxes.
5. Build on F: and install through the launcher's real `PackManager` with explicit
   scratch data/profile roots. Reuse the 805/807 local harness recipes, adjusting
   their source/dependency paths. Take before/after hashes of the read-only input.
   Never use the owner's writable game/profile paths.
6. Run hidden native IA and Mech Lab selection with HD off and on. Establish
   actual draw submission at each LOD, not merely two loaded files; walking must
   advance the live pose and position; firing must consume ammunition and emit
   from the authored firepoints. Capture a stock mech in the same scene and compare
   its resource/visual state with a stock control. Saved replay and content-report
   inventory do not substitute for those checks.
7. Verify multiplayer matching with the pack on both peers, missing on one peer,
   changed behavior-affecting sharing, and cosmetic-only changes. Identify whether
   evidence is an in-process native hash/lobby test or an actual two-peer session.
   Preserve those distinctions in the final acceptance report.

Do not label the outcome donor-free, playable or complete until the corresponding
gates pass. This design note supplies none of the fixture or native evidence.
