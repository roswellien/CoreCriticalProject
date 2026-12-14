# Terrain and world-geometry queries

How the game tests points against the polygons of world models, such as the terrain
meshes its moving units stand on. The same model polygon arrays are drawn by the
renderer, so these queries read what the player sees.

Profile `mw3-us-1-2-retail`, image SHA-256
`95bc2c114c9b2e5c5ada8e40ca78cc79470f862e45313ffad0d1e8e6d4d916bf`. Studied
2026-12-11 in Ghidra 12.1.4 with the default analysis. Addresses are virtual
addresses at image base `0x400000`; RVAs are the address minus `0x400000`. To
repeat the work, import that `Mech3.exe` into Ghidra and go to each address; the
[README](README.md) has the details and the section format.

Offsets on a model used below: `+0x08` a flag byte, `+0x10` the polygon count,
`+0x14` the vertex count, `+0x34` the polygon records (36 bytes each), `+0x38` the
vertex positions (three floats each), `+0x58` the index of the last polygon that
matched. On a polygon record: `+0` a flags word whose low byte is the corner count
and whose bit `0x400` marks a strip, `+8` a pointer to its corner indices.

## sub_0054C5F0

**Name and confidence:** `sub_0054C5F0`, likely.

**Kind:** the game's own code.

**Extent:** `0054C5F0` to `0054CAC0`, 1,233 bytes.

**Callers:** three node walks: `004EE790`, `004EEB50` and `004EEC10`. `004EE790`
is reached from `004EE2F0`, which collects up to 24 probe points, finds their
grid cells and visits nodes whose flags word at `+0x24` has both `0x4` and `0x8`
set. It passes each matching node's model (`node+0x3c`) here in EDX, with the
probe points and result buffers that `004EE2F0` stored in globals.

**What it does,** in outline. It does nothing when the model pointer is null or
the polygon count is zero.

1. Picks the vertex source: the positions at `+0x38`, or, when flag `0x08` at
   `+0x08` is set and the fields at `+0x1C` and `+0x24` are both non-zero,
   positions that `005220E0` builds from `+0x44` into a scratch buffer (likely
   a morph; not studied).
2. Transforms every vertex through the current matrix into a second scratch
   buffer, or copies them unchanged when a global says no transform is active.
3. Tests the polygon at `+0x58` first. An ordinary polygon's corners are copied
   to a scratch triangle list and passed with the probe data to `0054C330`.
   A strip polygon (bit `0x400`) is tested one triangle at a time: while doing
   so the low byte of its flags word is set to 3, and restored afterwards.
   Triangle k (k from 2) uses corners k-2, (k-1)|1 and k&~1, so every other
   triangle has its last two corners swapped and all keep the same winding.
4. If that polygon gave no hit, tests every other polygon the same way, stopping
   at the first hit and storing its index at `+0x58`.

**Reads and writes:** reads the model fields above and the probe globals set by
`004EE2F0`; writes two scratch vertex buffers, a scratch triangle at
`007473A4`, the polygon flags byte (temporarily, for strips) and `+0x58`.

**How the host reaches it:** the recompiled host runs a lifted copy; no native
override touches it.

**Why this name:** it keeps its `sub_` name. The reading above covers the
strip triangle order, which the welded terrain exporter in
`games/mw3/mod-tools/editor/core/extract_assets_3d.py` copies, and the main
loop. `0054C330`, which decides a hit, is not written up here, and not every
branch of steps 1 and 2 is described, so this is `likely`, not `confirmed`.

**Still unknown:** exactly what `0054C330` returns and records per hit; the
global that skips the vertex transform; whether the second scratch buffer is
shared with the renderer.
