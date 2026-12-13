# Tessellated C1 ground (prototype, issue 1006)

Renderer roadmap item WP11 for Operation 1's ground: real geometric depth near
the camera, drawn only, up to 0.1 m (the owner's choice). It builds on the
draw-only terrain of [the carved cliffs](c1-cliff-carving-prototype.md) (issue
1003). The game keeps reading the original terrain for ground height, shots,
collision and craters.

Pre-built geometry can't do this: C1 has about 18 km² of `txgter_1` ground,
and 0.1 m bumps need triangles under a metre (tens of millions of them). The
GPU subdivides the ground instead, only near the camera.

## What it does

- **Ground patches.** `games/mw3/mod-tools/editor/core/terrain_detail.py`
  now also cuts ground polygons whose texture matches `txgter_1*` (option
  `--ground-texture`) and has a height master into flat patches: halved until
  no edge is longer than 24 m (`--patch-edge`), so 16 m legs and 22.6 m long
  sides. C1 gives 160,183 patch triangles in 439 models. Edges are cut by the
  cliffs' rule (by length alone), so neighbours share every patch corner.
- **Sidecar `CCTDTL04`.** Adds a table of ground height images, the height
  masters shrunk to 64 pixels (half a metre per pixel at C1's 32 m texture
  repeat) and stored as bytes, and a height image index per polygon. Polygon
  flag bit 1 marks ground patches. The runtime still reads `CCTDTL03`.
- **"May move" bit.** Each patch corner's normal is 2 units long where the
  ground may be displaced and 1 unit where it must stay: on any original edge
  that is not shared by exactly two patch triangles with the same texture
  mapping (texture seams, edges against cliffs, roads, water, models left
  original, the terrain's open border). "Same mapping" means bit-identical
  texture coordinates: a whole number of repeats apart would sample the same
  texels in exact arithmetic, but not bit for bit on the GPU. C1: 286,252
  corners may move, 24,651 stay. About 70% of C1's shared ground edges are
  texture seams (the two sides' texture coordinates differ), so displacement
  fades to zero within a quarter patch (about 3-4 m) of them.
- **Option.** `--cc-ground-tessellation 1` (default 0) needs
  `--cc-terrain-detail` and per-pixel lighting. With it, the model draw
  (`gmod_detail.cpp`) hands ground patches to the GPU path as their own
  material slots, one height image each; the CPU draws everything else.
  Without it, or on a GPU without `tessellationShader`, patches draw from the
  game's own model exactly as before.
- **Tessellation.** A tessellated variant of the native geometry pipeline
  (`vk_scene.hpp`, pipeline key bit 63; shaders `native_ground.vert/.tesc/.tese`
  and the shared rules in `ground_tessellation.glsl`). Each edge's factor
  comes from that edge's length and its midpoint's distance to the camera:
  0.25 m pieces up close, growing by 2 cm per metre, at most 64 per edge, and
  untessellated beyond about 166 m. Points move along the interpolated normal
  by up to 0.1 m from the height image, sampled through the polygon's own
  texture coordinates, so bumps follow the painted ground. Displacement fades
  out between 60 m and 150 m. The shading normal is tilted by the height's
  slope; normal maps apply on top as before.
- **No cracks.** Both patches sharing an edge compute its factor from the
  same two points with order-independent operations, combine an edge point
  from its two end corners in an order fixed by their positions, and get a
  "may move" weight along the edge that depends only on its two end corners.
  The height image is bound by the sidecar's own index, not through the
  parallax ground admission (which checks the original model's polygons and
  stalled or threw for draw-only geometry in #1003).
- **Sun shadows.** With the option on, every sidecar mesh casts, and ground
  patch tiles draw into the shadow map through a tessellated shadow pipeline
  (`shadow_ground.*`) with the same rules, around the same camera, so shadows
  come from the displaced ground. Ground-only meshes cast only while the
  ground is tessellated, so with the option off shadows are as before.

## Checks

- `games/mw3/mod-tools/tests/test_terrain_detail.py`: patches no longer than
  the limit, flagged with their height image; bit-identical points and "may
  move" bits on both sides of a shared edge across models; open borders,
  texture seams, whole-repeat texture offsets and edges against other terrain
  stay.
- `mw3ground_tessellation_checks` (CTest): the shaders' edge rules, written
  out in C++ with the same float operations (edge points with a fused
  multiply-add, the worst case a compiler could choose), over 200,000 random
  shared edges and cameras. Within each pass (visible and shadow), both
  patches of a shared edge get identical factors, and in all six corner orders
  of either patch identical edge points, normals and "may move" weights, with
  the active corners picked from the weights as the shader does. The shader's
  constants are read from `ground_tessellation.glsl`. Removing the canonical
  corner order or the order-independent factor makes it fail. Not covered:
  the GPU's tessellator placing an edge's points identically from both sides
  (the Vulkan specification's invariance rule; the visual check covers it),
  and bit-identical factors between the visible and shadow passes, which
  measure the camera distance differently (camera space against world space).
  Those distances differ only by float rounding, about 1e-7 of their value;
  a fractional factor then differs by about 1e-5, and the points along an edge
  move by that fraction of a segment (at most 0.25 m near the camera), a few
  micrometres, against the shadow map's 0.1 m texels and 0.05 bias. It opens
  no gap within either pass. Ground shadow
  tiles keep world coordinates, so tiles sharing an edge see identical
  inputs, and the same height samples: patch edges only let displacement
  through where both sides' texture coordinates are bit-identical.

## Measured (RX 9070, HD Operation 1 pack, `--cc-lighting normal --cc-pom high`)

Free camera 1.5 m above `txgter_1` ground near C1's first mesa (`--fly c1 --pos
-1680 4.5 -1250 --look 323 8`), sunrise sun at 6° (`--cc-sun 345 6`),
uncapped (`--cc-vsync 0`), mean of frames 300-1800 from the fly frame timer:

| | ms per frame |
| --- | --- |
| Option off (cliffs only), sun shadows on | 0.507 |
| Ground tessellation on, sun shadows on | 1.129 |
| Option off, sun shadows off | 0.506 |
| Ground tessellation on, sun shadows off | 0.522 |

The visible ground costs about 0.02 ms: patches outside the view are dropped
before tessellation. Most of the 0.62 ms is the shadow pass: with the option
on, all C1 ground within the shadow region casts sun shadows (it cast none
before), tessellated within 166 m of the camera and flat beyond, where it is
the same surface. Halving the shadow pass's tessellation saved only 0.02 ms,
so it stays at full detail.

- **Ground with the option off** matches the original: mean colour near the
  camera 52.4/30.3/13.0 (option off) against 52.4/30.3/13.0 (no sidecar).
  With the option on it is 52.1/30.1/12.9: the GPU path's lighting matches
  the CPU path's (the ground's baked vertex colours make no visible
  difference here), and the bumps add light and dark undulation at a low sun.
- **Cracks:** a 35° downward view over the ground at a 6° sun shows no
  background through the ground (no sky-coloured pixel below the horizon).
- **Shadows:** the shadow debug view (occlusion in red) shows the same shadow
  region on tessellated and flat ground, and the shadowed ground is equally
  dark (mean 24.9 in both). Dropping patches outside the view, drawing far
  tiles flat and reordering casters left the image pixel-identical.
- **Mission:** c1m1 with the full pack set and the option on ran 12,000
  frames with a scripted walk (about 100 m toward the first objective,
  external view) and closed cleanly; no gaps or holes showed. Foot contact and
  footprints were not conclusively checked: the captures came at dusk with the
  feet hidden by the camera angle, and the scripted runs reached different
  moments of the mission, so on and off could not be compared frame for frame.
  By construction the drawn ground is within 0.1 m of where feet are placed.
- After the review fixes (ground no longer also casting as a flat model, ground
  shadow tiles in world coordinates, stricter seams), the crack and shadow
  checks were repeated; the game then started on the integrated Radeon
  instead of the RX 9070 (the RX 9070 failed the window's surface check that
  day), so only on-against-off comparisons were made: no background through
  the ground, shadowed ground 48.5 (on) against 48.3 (off). The frame times
  above are from the RX 9070, before those fixes, which only remove work.

## Building and running

```
python games/mw3/mod-tools/editor/core/terrain_detail.py <c1 gamez extraction> c1-ground.bin \
    --height-dir <C1 height masters>
mw3 <install> --mission c1m1 --cc-terrain-detail c1-ground.bin --cc-ground-tessellation 1 \
    --cc-lighting normal ...
```

`--no-ground` writes the cliff-only sidecar of #1003. The sidecar (about
160 MB for C1) and its inputs are local files and stay out of Git.

## Limits

- Draw-only: mechs stand and shots land on the original ground, up to 0.1 m
  from the drawn surface.
- Tessellated ground loses the parallax height effect: like the carved walls
  it skips the parallax ground admission, so only its normal maps remain. Its
  bumps are coarse (a metre and up); the parallax effect's finer grain is gone
  while the option is on.
- Texture seams flatten a 3-4 m strip along about 70% of C1's ground polygon
  edges.
- `txgter_1` only, C1 only. The surface material contract's
  `max_displacement` and `tessellation_cap` fields are not read yet.
- The game culls a node by its original bounds, so a bump (at most 0.1 m) at
  the screen edge can be culled a moment early.
