# Terrain polycount and the ground query — 2026-12-11

Investigation only. Nothing in the game, launcher, runtime or packs was
changed. The question was whether MW3's terrain could be replaced with
higher-polygon models, and what the game's own ground-height code would
make of that.

**Short answer (inferred, see below):** the terrain the player sees and the
ground the game simulates on appear to be the same polygons in guest memory.
The proposed way to raise terrain detail without changing gameplay is a
visual-only replacement drawn on the GPU that never writes into the original
mesh arrays. Wherever its shape differs from the original surface, foot
contact, shot impacts and sight lines still follow the original, so differences
must be checked rather than assumed harmless.

Evidence labels follow [the reverse-engineering workflow](reverse-engineering.md#evidence-rules):
**Observed** (read directly), **Inferred**, **Hypothesis** and **Unknown**.

## Executable and tools

- Original `Mech3.exe` 1.2, SHA-256
  `95bc2c114c9b2e5c5ada8e40ca78cc79470f862e45313ffad0d1e8e6d4d916bf`
  (the project's pinned retail image).
- Ghidra 12.1.4 through REA (the reverse-engineering tool server used in this
  project), default auto-analysis. Addresses are VAs; the image base is
  `0x00400000`.
- Terrain counts come from a local GameZ extraction of operation C1
  (`local/mod-cache/c1_gamez/`, not in Git) and the welded terrain exports the
  mod tools produce
  ([`extract_welded_terrain`](../games/mw3/mod-tools/editor/core/extract_assets_3d.py)).
- A public third-party MW3 rebuild, [`telltaleatheist/mw3-re`](https://github.com/telltaleatheist/mw3-re)
  (MIT), pointed at the functions below. Its notes used here are
  `docs/movement-ground.md`, `movement-collision.md`, `movement-jump.md`,
  `mission-start.md` and `vehicles.md`. Its claims were checked in the
  executable where this document says Observed. Where it says "per the mw3-re
  notes", the claim was not independently verified.

## How terrain is stored

**Observed** in the C1 extraction:

- There is no heightmap. Terrain is a set of mesh nodes inside C1's
  `gamez.zbd` (the other operations are expected to match; inferred). Each node
  belongs to one 256 m × 256 m grid cell (its `area_partition`), and a cell can
  hold several nodes. C1's grid is 19 × 22 = 418 cells.
- C1 has 1,025 nodes flagged `terrain`, of which 876 carry a model. Those 876
  models hold 8,419 polygons (quads and larger as well as triangles), which is
  10,763 triangles once triangulated, and 11,021 vertices.
- Per model that is 12 triangles on average, at most 211. The models fall in
  418 cells, up to 7 per cell, so per cell it is about 26 triangles on average,
  at most 326.
- Measured polygon edges have a median length of about 73 m (10th–90th
  percentile 13–129 m), which is why hills look faceted.
- Land nodes are mostly named `g<digits>`, with `ocean…` and `river…` nodes
  for water. Names do not tell terrain from other objects (some `g<digits>`
  nodes are not terrain); the `terrain` flag does.
- 875 of the 876 are also flagged `altitude_surface` and `intersect_surface`.

Welded terrain totals per operation, from the mod-tools exports:

| Operation | Triangles |
|---|---|
| C1 | 10,231 |
| C2 | 11,166 |
| C3 | 19,124 |
| C4 | 17,747 |
| T1 | 3,720 |

The welded C1 count is lower than the per-node count because the exporter uses
the same node filter but only emits 3- and 4-vertex polygons, silently skipping
polygons with five or more vertices. All five welded totals therefore undercount
slightly.

## The ground query

### `sub_004EE2F0`: multi-point ground query

**Inferred:** the main terrain height query used by moving units (evidence
below). Its assertion messages name a source path under `zClass\cls_`; the
mw3-re notes give the file as `cls_di.c`.

- **Observed:** it accepts up to 24 probe points; more triggers the assertion
  "More test pnts than space for" and the count is clamped to 24.
- **Observed:** for each point it computes a grid cell from the world's origin
  and cell scale (`floor((x - origin) * scale)`, the same for z). A point off
  the grid either drops out or, when the world wraps, is moved into the stored
  cell through `sub_004F1F10` and moved back afterwards.
- **Observed:** it visits each distinct cell's nodes, then the world's own
  children. It only passes on a node whose flags word at `+0x24` has both the
  `0x4` and `0x8` bits set. Matching the flag names used by mech3ax (the
  community MW3 archive tool the mod tools use), these are ACTIVE and
  ALTITUDE_SURFACE (inferred).
- **Observed:** direct callers are `sub_004765B0`, `sub_004A2190` and
  `sub_004A23F0`. Per the mw3-re notes these are the mech ground-following
  update and two vehicle routines. `sub_004A23F0` is the tracked suspension
  (`vehicles.md`); `sub_004A2190` is the BASIC mode's ground, which no shipped
  mission vehicle uses (only the editor/camera "stealth" object).

### `sub_004EE790`: node walk

- **Observed:** checks the same two flag bits again, then switches on the node
  class at `+0x34`. For object-type nodes it calls `sub_0054C5F0` on the node's
  model (`node+0x3c`), then recurses into child nodes that also have both bits.
- **Inferred:** the calls just before the model test (`sub_0051E930`,
  `sub_0051FEE0` / `sub_00521670`) push the node's matrix, so the model is
  tested in world space.

### `sub_0054C5F0`: polygon test against the model

- **Observed:** reads the model's polygon count at `+0x10`, its vertex count at
  `+0x14`, its 36-byte polygon records at `+0x34` and its vertex positions at
  `+0x38`. It transforms the vertices through the current matrix and tests each
  polygon with `sub_0054C330`. Polygons whose flags word has bit `0x400` set are
  treated as strips and tested as triangles: while doing so it temporarily sets
  the low byte of that polygon's flags word (its vertex count) to 3, and
  restores it afterwards.
- **Observed:** the model's last matching polygon is kept at `+0x58` and tested
  first on the next query.
- **Inferred:** these are the same offsets the renderer path reads in
  `sub_0053F2E0` (see the
  [GPU world-geometry prototype](archive/gpu-world-geometry-prototype-2026-10-15.md#recovered-contract)).
  The ground and the drawn terrain are one set of data in guest memory.
- Per the mw3-re notes: the test is a flat x/z point-in-polygon check, not a
  ray. A polygon counts when its normal faces up and its height at the point is
  at or below a supplied ceiling. Up to 32 hits are returned per probe, unsorted.

### Related queries expected to use the same terrain meshes

- **Observed:** `sub_004EDAB0` is a single-point variant with 13 direct callers.
  They include `sub_004161C0`, `sub_004162C0` and `sub_00462A10`. Per the
  mw3-re notes, `sub_004161C0` places a mech on the ground at spawn
  (`mission-start.md`) and `sub_004162C0` finds the ground under the torso for
  landing dust and splashes (`movement-jump.md`). `sub_00462A10` is each foot's
  ground update; a static call does not show that path runs in normal play
  (see the foot note below).
- **Observed:** `sub_004EED90` has 12 direct callers. Per the mw3-re notes it is
  the segment query weapons use for shots, which tests nodes with the INTERSECT
  flag. Terrain nodes carry that flag, so shots and line-of-sight tests are
  expected to hit the original terrain triangles too (inferred).
- Per the mw3-re notes (`movement-collision.md`), `sub_004EFCD0` is a separate
  segment query for mech and vehicle body collision against nodes with the
  ACTIVE and INTERSECT flags. Near-vertical faces block movement, so steep
  terrain polygons would act as walls (inferred).

## How a mech follows the ground

Per the mw3-re notes; not independently verified here:

- Each mech owns a hidden "skis" object with seven probes: front, middle and
  back on each of two skis, plus one in the centre. The skis are 12 m long
  (4 m for Elementals). The middle probes follow the feet's z position. All
  probes go to `sub_004EE2F0` in one call. In the simplified mode (low detail,
  or an inactive mech) only the centre probe is used and the others copy it.
- For each probe the highest hit within a step height above it is used as the
  ground. Water is a separate flat surface and never counts as ground.
- When the mech is not airborne and is less than 3 m above the ground, it is
  snapped onto it. A step more than 3 m high at the front or back, with no
  clearance, pushes the mech back along its forward axis.
- The body never tilts; only its heading turns. The legs follow slopes through
  the pitched ski frames and leg IK.
- A foot's ground height and contact come from the ski parabola and the nearest
  probe's contact, not from a fresh query. The two switches for extra checks
  under the feet are described as never set, so whether the foot routine's call
  to `sub_004EDAB0` runs in normal play is not established.

## What this means for higher-polygon terrain

- **Visual-only replacement keeps the original gameplay (inferred).** If the new mesh
  lives only on the GPU and the original model arrays stay untouched, every
  ground, foot and shot query returns exactly what it does today. This is the
  same pattern the mech replacements use
  ([`mesh_override_stage.inc`](../tools/remaster-launcher/native-overrides/mesh_override_stage.inc)).
- **Check every difference in shape.** Feet, units and shot impacts land on the
  original polygons. A starting point for experiments is to match the original
  at its vertices and edges and stay within about half a metre elsewhere. That
  value is unvalidated (hypothesis); neither the 3 m snap nor the ski length
  establishes it. Wherever the new surface differs, foot contact, footprint
  decals (laid 5 cm above the original ground, per the mw3-re notes), shot
  impact effects and sight lines need checking. That includes unwalkable slopes, which can
  still be hit by shots or block sight.
- **Never write into the guest mesh.** The polygon cache at `+0x58` and the
  polygon flag bytes are written by the queries themselves (observed), so the
  original arrays must stay owned by the game.
- **Rounder walkable hills need a gameplay change.** Making the visible shape
  differ substantially would mean redirecting these queries to the new surface.
  That would change ground following and shot and sight intersections, may
  affect AI pathing (unknown, see below), and needs the owner's approval and its
  own validation.

The rendering side of a replacement is described in the archived
[bounded terrain CPU-removal investigation](archive/terrain-cpu-removal-2026-10-17.md)
and the [GPU world-geometry prototype](archive/gpu-world-geometry-prototype-2026-10-15.md).
Neither replaces the original terrain mesh.

## Open questions

- **Unknown:** whether AI pathing reads these terrain triangles directly or uses
  separate navigation data. Not inspected.
- **Unknown:** the roles of the `sub_004EDAB0` callers not named above.
- **Hypothesis:** the half-metre tolerance above. It needs an in-game test of
  foot contact, shot impacts and sight lines on a few cells before any authoring
  at scale.
- **Unknown:** whether the foot routine's `sub_004EDAB0` call runs in normal play.
- Per-node and per-cell counts were measured for C1 only; the other operations'
  totals come from the welded exports, which skip polygons with five or more
  vertices.
- No symbol records were added to [`games/mw3/symbols/`](../games/mw3/symbols/README.md).
  The functions keep their `sub_` labels until a record with slice digests is made.
