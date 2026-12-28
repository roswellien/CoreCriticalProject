# Experimental GPU geometry

This preview moves eligible stock and immutable prepared model rendering to GPU
geometry before the original CPU vertex preparation. It is an initial slice of
issue #13, not complete geometry offload or a qualified performance improvement.
The default remains `legacy`; `--original` retains its existing meaning.

Use a Core Critical Vulkan backend and an explicit window size:

```text
mw3 --cc-vulkan --window 2560x1440 --cc-geometry partial
```

The geometry modes are:

| Mode | Behavior |
| --- | --- |
| `legacy` | Existing rendering path and default selection. |
| `partial` | Submit supported stock and rigid prepared models early; report remaining CPU model routes and non-sharp draw attempts. |
| `gpu` | Reject unsupported models and CPU 3D draw calls visibly. Expected to fail in ordinary missions until remaining families migrate. |
| `cpu-reference` | Use the same stock/prepared geometry and modern materials with CPU transforms, clipping and projection for development comparisons. |

`--cc-geometry-debug normals` displays normals for accepted geometry and requires
an explicit geometry mode. It is a correctness view, not a performance profile.

Current admission covers opaque, ordinary type-0 meshes with valid supported
materials. Position/normal transforms, projection, clipping and fog execute on
the GPU for accepted models. Unsupported alpha/cutout, material priority,
scrolling, cycles, overlays, model lights, morphs and mixed-bone prepared deformation
retain explicit partial-mode CPU routes. Billboards, points, particles and weather
are not migrated. Strict mode exempts explicitly marked 2D compositor draws;
depth-always state alone does not identify a permitted HUD draw.

In `partial` and `gpu` modes, the four untextured screen-space 2D families
(`screen-2d-canvas-rectangle`, `screen-2d-canvas-stroke`, `screen-2d-hud-panel`,
and `tint-quad`) route compact 64-byte `Screen2DRecord` primitives through
`Render3D::submit_screen_2d` and expand corners and anti-aliased stroke feathers
on the GPU in `screen_2d.vert` (reusing `d3d_scene.frag` / `soft_scene_frag`
and shader-side stroke clipping with the reference's 8-bit intersection alpha
rounding). Records retain CPU-normalized directions, lengths and original
polyline miters; circles use CPU-computed directions per arc, in ring order.
Stroke clipping and viewport scaling use exact 48-bit integer significand
products/remainders to correct Vulkan's approximate division to binary32
nearest/even for the admitted normal stroke operands (including zero numerator).
This arithmetic argument uses core integer operations and separately rounded,
NoContraction multiply/add/subtract with explicit `RoundingModeRTE 32`; it assumes
no fused FMA capability. GPU screen-2D requires `VK_KHR_shader_float_controls`
(promoted to Vulkan 1.2; explicitly enabled on this Vulkan 1.1 instance),
`shaderRoundingModeRTEFloat32 == VK_TRUE`, and `roundingModeIndependence` equal to
`32_BIT_ONLY` or `ALL`. The implementation conservatively declines `NONE`, rather
than imposing rounding modes on other widths. There is no float-controls feature
bit to enable. Unsupported devices never create the screen-2D shader module:
partial mode counts CPU fallback and strict GPU throws `float32-rte-unsupported`.
The bounded integer/half-pixel centres, CPU directions and miters, clip distances
and integer viewport extents keep nonzero operands/results normal and finite;
zero numerators are handled explicitly. Denormal preservation is not required
for this admitted domain; this is not a general-purpose divider. The
embedded-SPIR-V check enforces that contract, and CPU emulation covers perturbed
quotients including exact power-of-two quotients, the unfused-FMA failure and the
RTE-versus-RTZ scaling counterexample. Exact end-to-end fixture pixels,
including fractional-density radar strokes, have been checked on the RX 9070
in both GPU modes; other GPUs and complete live-scene parity remain unverified.
Self-crossing polylines retain per-segment GPU order rather than the reference's
whole-core/whole-feather strip order. The backend fixture asserts exact parity
for its authored self-crossing shape; general crossing parity remains unproven.
Successful GPU screen-2D
submissions are counted
in `cc::geometry::Statistics::screen_2d` and never in `cpu_census_`. If the GPU
2D pipeline is unavailable or the bounded per-scene primitive buffer is full,
`partial` mode falls back to the counted CPU TL route with its named `CpuReason`,
while strict `gpu` mode fails visibly. GPU screen-2D admission requires a HUD
scene. World-scene panels retain their reference TL atmosphere, sky/range and
temporal ownership passes: partial mode counts their CPU fallback; strict mode
reports `world-scene-unsupported`. This means the world-panel CPU census remains
nonzero. Clipped strokes measure the reference clipper without emitting a TL
vertex stream. Wholly inside strokes use the same closed-form strip charges
(line: 30 expanded vertices / 2 commands; circle: 18 per arc / 3 commands;
polyline with V points including closure: closed 18(V-1) / 3, open 18V-6 / 2).
These strokes also bypass GPU clipping and its unused fan slots. Fallback
rebuilds the original whole strips.
`legacy` and `cpu-reference` retain the
original CPU TL vertex construction unchanged. Textured `state.sharp` CPU canvas
draws remain excluded from `cpu_census_` with unchanged admission and sampling,
and are reported separately via `sharp_cpu_canvas_draws`.

Rigid prepared batches keep their selected albedo/normal maps and native pose
decisions. Their immutable VBO and small per-draw matrices replace the former
per-frame CPU transformed-and-lit stream, including near/far crossings. Accepted
early replacements bypass stock registration and rendering vertex/polygon loops.
Partial mode can also GPU-submit an immutable replacement at the later model
callback when the stock producer has required side effects. Such a late draw
does not count as an early producer bypass. CPU deformation remains explicit.

In `partial` and `cpu-reference` modes, the CPU geometry census attributes each
remaining CPU model invocation to its first refusal reason in decision order
(first-refusal-wins). If the stock producer already counted a refusal before
`begin_model_draw`, any late CPU-deformed prepared batches for that invocation
preserve that original reason and interned name instead of recounting the model
under `prepared-cpu-deformation`; strict `gpu` mode reports the same chosen
reason.

Model names are owned copies of the node's 36-byte name field, with ASCII control
bytes replaced. Unnamed models keep `(unnamed)` for both model and draw counts;
non-model producers and overriding effect/flare reasons use their own labels.
The identity cache keeps the first observed name until the next load-epoch reset,
including when a live node is renamed in place. The summary's `interned_names`
also includes pre-interned static producer labels, even with zero CPU submissions.

Geometry modes select modern fog/material behavior: horizontal Euclidean distance
and world altitude, with per-pixel lighting when selected. The legacy mode keeps
the existing native fog approximation and prepared diffuse path. GPU/reference
comparisons establish the modern path's consistency, not pixel identity with
legacy materials or complete original lighting/shadow coverage.

`--cc-render-thread 1` independently enables a separate CPU render worker. See
[render-worker ownership and validation](render-worker.md). It defaults to `0`.

The shared `renderer/geometry` module contains owned resources, portable reference
algorithms and its vertex shader. Registration consumes borrowed arrays once per
revision, normalizes GameZ corner order and retains immutable resource identities.
Runtime adapters live outside it. Model mutations invalidate registration;
submitted resources remain owned until their GPU work completes. No per-draw
source-vertex scan or GPU vertex readback establishes resource lifetime.

With `MW3_CORE_CRITICAL_VULKAN=ON`, Release validation includes
`mw3geometry_checks`, `mw3ccvulkan_geometry` and `mw3ccvulkan_geometry_wsi` in CTest.
These cover early stock/prepared bypass, revisions, FP state, strict rejection,
indexed GPU draws, prepared GPU/reference images, clipping, fog, normal maps,
normal orientation and resource retirement. Portable worker ownership/failure
checks and threaded DXGI/WSI/material/geometry fixtures run separately.
Live scenario coverage, GPU light lists/shadows, deformation, temporal history,
the current-runtime adapter and both-card performance qualification remain open.

The optional `MW3_BENCHMARK_TIMESTAMPS` environment variable names a CSV output
path and requires `--frame-times`. It buffers native post-present counters and
writes once after the loop. These are host wall-clock intervals, not GPU pass
timestamps or scanout measurements. Keep correctness captures separate from
capture-free matched performance runs.
