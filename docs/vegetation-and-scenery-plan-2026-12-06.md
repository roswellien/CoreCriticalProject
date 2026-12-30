# Vegetation and scenery plan

## Status

This plan records the December 6 decisions. The inventory and open questions
below describe that investigation. For the later Operation 1 prototype, see
[PR #911](https://github.com/roswellien/CoreCriticalProject/pull/911).
Its branch reports campaign and Instant Action checks on a placeholder tree.
Those results cover the tested placements only. The remaining scenery,
scatter and editor work still needs separate validation.

The plan covers two pieces of work:

1. Upgrading the trees and shrubs the original game already places, the same
   way the mech models were upgraded.
2. Adding trees, grass, rocks and small plants to the maps.

## What the owner asked for

Recorded on 2026-12-06:

- Add vegetation such as grass, trees and small rocks to the game.
- Upgrade the existing tree models, as was done for the mechs.

Decided on 2026-12-06:

- **New models are CC0.** The owner picks a CC0 model to stand in for each
  original tree, shrub and rock. MechWarrior 5 vegetation isn't used.
- **Vegetation is added to the maps, not only upgraded.** New vegetation is
  placed with the map editor that is in progress, and procedurally on the
  campaign maps.

## What the original game has

Counted from each operation's `gamez.zbd`, unpacked with mech3ax 0.7.0-rc3. An
object counts as vegetation when its models use a tree, shrub, stump or rock
texture. Heights are measured from the near model, in game units.

| Operation | Object | Placed | Height | Triangles, near / far | Destroyed state |
| --- | --- | --- | --- | --- | --- |
| Training (t1) | Dry shrub group | 3 | 1.7 | 49 | None |
| 1 (c1) | Large dry tree | 28 | 11.1 | 40 / 12 | Stump and 8 debris pieces |
| 1 (c1) | Small dry tree | 21 | 5.7 | 51 / 10 | Stump and 8 debris pieces |
| 1 (c1) | Dry shrub group | 58 | 1.7 | 49 | None |
| 1 (c1) | Single dry shrub | 53 | 1.9 | 7 | None |
| 1 (c1) | Shrubs and rocks, spread out | 8 | 3.4 | 86 | None |
| 1 (c1) | Tumbleweed | 1 | 1.6 | 30 | None |
| 2 (c2) | Pine tree | 26 | 13.5 | about 50 / 16 | 10 debris pieces |
| 2 (c2) | Shrub | 8 | 2.8 | 16 | None |
| 2 (c2) | Fallen trunk with roots | 2 | 4.4 | 28 | Debris pieces |
| 2 (c2) | Rock rubble pile | 2 | 3.5 to 13 | 12 to 46 | One of the two |
| 3 (c3) | Large bare tree | 11 | 13.6 | 186 / 17 | Debris |
| 3 (c3) | Small branched tree | 12 | 6.1 | 42 | Debris |
| 4 (c4) | Pine tree | 40 | 8.1 | 48 / 14 | 6 debris pieces |
| 4 (c4) | Yucca | 20 | 1.6 | 10 | None |
| 4 underground (c4b) | None | 0 | | | |

What this shows:

- **There is very little vegetation.** The local inventory lists 293 placements across 15
  designs, including the two Operation 2 rubble piles.
- **Trees can be destroyed.** A tree has a healthy state, usually with two
  detail levels, and a destroyed state made of a stump and separate debris
  pieces. A replacement that only covers the healthy tree would turn back into
  the original debris when shot or walked through.
- **There are no small rock props.** Rock textures appear only on terrain,
  cliffs and walls, apart from two rubble piles in Operation 2.
- **Terrain soil types don't describe the ground.** Almost every material has
  the soil type `Default`, so placing grass by soil type won't work. Placement
  has to use terrain texture names such as `gter`, `gmud`, `gmoss` and `ltsand`.

Limits of the count: an object using an unrelated texture would be missed, and
each operation's world is shared by its missions and Instant Action maps.

The installed 1.2 archives match the 293 inventoried nodes and 15 example
layouts. A native loader probe also matched the placement subtrees and
published the requested world source identities. The large Operation 1 dry
tree has seven slot sets across 28 placements, including one Instant
Action-only set. Each set has a near mesh, a far billboard, a separate blob
shadow, a stump and eight rigid debris parts. The first prototype covers 77
replacement slots and leaves the seven blob-shadow slots alone.

The three Training shrub placements use slot 50. Their translations are on
their child nodes, so a zero position in the placement export is insufficient
to identify baked geometry. All eight Operation 1 shrub-on-rock placements
have baked positions and need an owner decision before replacement authoring.

Operation 3's 23 placements use different model slots in the staged 1.0
archive. The existing observer withholds identities when the compatibility
hook transforms a 1.0 archive, so target the installed 1.2 archive first.
The Operation 3 shared reader contains `c3_trees.zrd`, which selects `tree**`
and controls debris motion. Mission-specific visibility still needs live
native checks.

## Part 1: upgraded original trees and shrubs

### How it works

The game keeps its original tree objects. Their position, collision,
destruction and any mission scripting stay exactly as they were. The renderer
draws a detailed replacement mesh in place of the original one, as it already
does for the mechs.

Every state needs a replacement: the healthy tree at each detail level, the
stump and each debris piece. Debris pieces move when a tree is destroyed, so
each is replaced as its own rigid part that follows the original piece.

### What the renderer needs

Prepared models today are bound to mech chassis: the binding is keyed by the
model's source asset name, such as `mech_madcat.flt`. World scenery needs its
own binding:

- **Identity.** Some shrubs come from named source files (`c1shrub.flt`,
  `shrubgroup1.flt`). Trees appear to be built directly into each operation's
  world. They need an identity that doesn't rely on names, for example the
  existing world source identity: archive member, SHA-256, byte count and
  model slot. The runtime publishes it for requested slots through the
  parallax material path. A scenery request must work independently of
  parallax and cover every applicable slot set. Validate the identity against
  the bytes the loader sees and keep live bindings scoped to its load epoch.
- **Rigid only.** Scenery has no skeleton, so the binding is simpler than a
  mech's.
- **Alpha cutout.** Leaves and pine needles need alpha-cutout materials, and
  shadows from those cutouts. Both are planned renderer work (WP07C and WP06B
  in the [renderer and feature parity roadmap](renderer-feature-parity.md)).
  Bare trees, trunks, stumps and rocks don't depend on them.

### Rules for replacement models

- **Stay inside the original shape.** Collision, line of sight and weapon hits
  still use the original model. A replacement should keep the trunk where the
  original trunk is and stay within about 10% of the original height and
  width, so shots don't hit invisible branches or pass through visible ones.
- **Two detail levels**, matching the original near and far models.
- **Triangle budget**: about 2,000 to 6,000 triangles for a near tree and 300 to
  800 for a far one. The largest map places about 40 trees, so most of them
  must be drawn with the far model at once; the budget is checked in phase 2.
- **Materials** follow the mech pipeline: colour, normal and material maps at
  the approved 12x-equivalent normal strength.

## Part 2: adding vegetation to the maps

New vegetation comes in two kinds, because tall and short plants affect play
differently:

| Kind | Examples | Added as | Collision and line of sight |
| --- | --- | --- | --- |
| Tall | Trees, large rocks | Real game objects, copies of the original tree and rock objects | Same as the original trees: they block line of sight and shots and can be destroyed |
| Low | Grass, small rocks, small shrubs | Renderer-only scatter, described below | None |

Both kinds can be placed two ways, and both write the same placement data:

- **By hand in the map editor.** Tall vegetation uses the editor's object
  placement step (phase 3 of the
  [map and mission editor plan](../games/mw3/mod-tools/map-mission-editor-plan.md)),
  which must already make added objects render, collide and be targetable.
  Low vegetation is painted and erased as scatter.
- **Procedurally for the campaign maps.** A generator reads each map's terrain
  heights and textures and proposes placements from rules: forest density by
  terrain type, clearings, keep-out areas and spacing. Its output opens in the
  map editor, where it can be adjusted by hand before it is packed. The same
  map always gives the same result.

Procedural placement must stay clear of anything missions depend on: spawn
points, navigation points, objective areas, roads, runways, building footprints
and the paths the AI drives along. Mission data that defines these is still
being decoded, so the first generator works on Instant Action maps and treats
campaign keep-out areas as hand-drawn until that data is understood.

Added tall objects change gameplay: they block line of sight and can stop shots.
They are therefore part of a map pack, never added to the stock campaign
baseline, and campaign maps with added trees need a playthrough before release.

### Why low vegetation is a separate system

The original engine's object lists and memory are sized for the original maps,
and every game object costs simulation time. The renderer draws low scatter
without adding simulation objects.

### Placement data

Placement is decided ahead of time, by the generator or in the editor, and
shipped in a pack:

- The placement file lists every item. Grass goes on grass and dirt textures,
  rocks on gravel and cliff bases, nothing on roads, water, runways or
  building footprints.
- Each placed item records its position, rotation, scale, variant and colour
  tint.
- The map is divided into square cells, about 64 units wide, each with its own
  list of items, so the renderer can skip whole cells at once.
- The same pack always gives the same result, with nothing random at run time.

### Gameplay rules

Low scatter is visual only:

- **No collision.** Mechs walk through grass, bushes and small rocks.
- **No effect on line of sight or weapons.** The AI sees and shoots through it,
  exactly as in the original game.
- **Height limit.** Because the AI sees through scatter and the player doesn't,
  tall scatter would hide enemies from the player only. Scatter stays below
  about 3 units, roughly knee height on a light mech. Trees are always game
  objects, which do block line of sight.

### Rendering

- **GPU instancing**: one draw per variant per visible cell.
- **Distance fade.** Grass fades out at a short range and rocks and bushes
  further out. The far limit follows the view-distance and fog table in the
  [weather and fog plan](weather-effects-plan-2026-11-17.md), so scatter never
  pops in visibly.
- **Wind sway** in the vertex shader for grass and leaves; rocks don't move.
- **Lighting** uses the existing sun, moon and hemisphere lighting, so scatter
  matches each map's approved lighting, including the faint night lighting.
- **Shadows** only from bushes and larger rocks. Grass receives shadows but
  doesn't cast them.
- **Grass under a mech's feet** bends or flattens later, as a separate step.

### Settings

- A density setting: Off, Low, Medium and High.
- Off in the stock campaign baseline, following the modular packs direction.
- A frame-time budget measured with the arena benchmark. A slowdown of more
  than 5% at the default density counts as a regression.

## Packaging

Both parts ship in environment packs, never in Git:

- New capabilities, for example `scenery-replacements` version 1 and
  `environment-scatter` version 1, declared by the runtime as described in
  [community content packs](content-pack-capabilities.md).
- Replacement models reuse the prepared-model formats where they fit.
- Placement files are per operation and per map, with sizes and hashes in the
  pack manifest like every other pack file.
- Each pack records the source and licence of every CC0 model.
- Added trees are map-pack content, packed with the map editor's output.

## Where the models come from

Public packs use CC0 models and record their provenance. The owner chooses one CC0 model for each original model in the
inventory, plus the extra grass, rock and shrub variants for scatter. Each
chosen model is recorded with its source page and licence in the pack.

Preparing a chosen model:

1. Scale it to the original's height and keep its trunk at the original
   trunk's position.
2. Make the near and far detail levels within the triangle budget.
3. Make the destroyed state: split the trunk into a stump and pieces that
   match the number of original debris pieces.
4. Recolour where needed so it sits with the map's approved lighting.

Picture sheets of every original model, and OBJ copies to measure against, are
kept locally under `local/vegetation-inventory-20261206/`; they are original
game assets, so they stay out of Git.

## Phases

Check the archive inventory against the native loader before starting the
scenery binding. Validate rendering phases in live native gameplay.

| Phase | Work | Done when |
| --- | --- | --- |
| 1 | Scenery binding: a replacement mesh drawn in place of one original world object, with healthy, stump and debris states | The Operation 1 large dry tree draws with a placeholder mesh in a live mission, and its destruction still shows replaced debris |
| 2 | Scenery replacement pack format and launcher support | Packs install, can be turned off and fail visibly on a runtime without the capability |
| 3 | First upgraded trees: the two Operation 1 dry trees, once the owner supplies CC0 models | Both trees pass near, far and destruction checks in campaign and Instant Action and meet the arena benchmark budget |
| 4 | Remaining original scenery | Bare designs follow the dry trees. Leafy designs wait for WP07C and WP06B. Confirm how to handle clustered shrubs with the owner before authoring them |
| 5 | Scatter prototype and pack support | Rocks and grass draw and fade on one Instant Action map, meet the arena benchmark budget and can be turned off |
| 6 | Map editor: paint low vegetation; place added trees once the editor's object placement works | Added trees collide, block line of sight and can be destroyed in a live mission |
| 7 | Procedural generator, first on Instant Action maps, then campaign maps once keep-out areas are known | A generated campaign map plays through with no blocked objectives, spawns or AI routes |
| 8 | Grass bending under mechs | Grass visibly flattens under feet with no frame-time regression |

## Open questions

- Which members, hashes and slots does the native loader expose in live
  campaign and Instant Action?
- Does the renderer see every original debris piece as its own draw when
  the native runtime destroys a tree?
- Which objects appear in which campaign mission and Instant Action map?
- Which mission records define spawns, navigation points and objective areas,
  so procedural placement can keep clear of them?
- Should scatter appear in the campaign by default once it's mature, or stay an
  opt-in pack?
