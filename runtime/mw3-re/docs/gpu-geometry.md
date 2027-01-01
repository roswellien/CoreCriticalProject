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

Validated offline admission covers opaque ordinary type-0 meshes with supported
materials and the qualified native type-4 variants described below. These include
one directional light, clouds, current native caches, constant cache updates,
scoped fog, varying vertex colour and native colour clipping. Live qualification
remains separate. Position/normal transforms,
projection, clipping and fog execute on the GPU for accepted opaque models.
Material alpha, unsupported texture types, material priority,
scrolling, cycles, overlays, model lights, morphs and mixed-bone prepared deformation
retain explicit partial-mode CPU routes. Billboards, points, particles and weather
are not migrated. Strict mode exempts explicitly marked 2D compositor draws;
depth-always state alone does not identify a permitted HUD draw.

The type-4 implementation in `partial` and strict `gpu` enters
the **native transparent queue**, interleaved with CPU effects at their original traversal positions.
Each owned range retains geometry, matrices, material bindings and texture
versions through intermediate renderer flushes and releases. The unchanged
native sorter uses signed bits of each piece's first surviving TL depth; its
reverse initial indices and exact equal-key permutation remain in use. Every
native transparent/overlay/view boundary retains its existing order.

The CPU measures only position/depth clipping to obtain the key and native
vertex charge, using the native guest-FP transform, projection and clip steps.
A conservative inside proof needs only the first corner's native depth. The raw
native-alpha producer shades, packs bytes and generates fan indices on the GPU.
The no-wait production domain is all-alpha models that are either uncut or
have all 64 retained point slots at positive zero. Nonzero-point cuts and mixed
opaque/alpha models remain counted `transparent-native-state` refusals. The raw
arithmetic fixture separately qualifies native clipping, including float colours
rounded after interpolation. Production does not read continuation state,
descriptors, vertices or indices back from the GPU, and emits no CPU TL stream.
The older uniform-constant route serves only backends without this producer;
this renderer keeps such models on the CPU when the producer is unavailable. Raw alpha strips remain counted CPU work.
`MW34_DEBUG_ALPHA_KEYS=1` enables a development cross-check
against the full native textured producer; it is off by default.

Sorted model draws use SRCALPHA/INVSRCALPHA, reversed-Z GREATEREQUAL, depth
writes off, texture/diffuse alpha MODULATE and no alpha test. Native packed
colour and specular/fog bytes are retained independently of modern geometry
lighting and raw fog factors. These draws exclude opaque sun, normal/POM/material,
damage-tint, fixture and terrain sampling adapters, as the native blended TL
route does. The raw TL vertex module retains native canvas scaling, projection,
clip and depth state without opaque sun/skin descriptors. The queue consumes
the current device fog colour at its native flush boundary, including native
integer colour quantization and later fog sends.

Admission precedes native shading. A single full directional light (or no
lighting), optional clouds, no-sun models and already-current native static
caches are available in that all-alpha wait-free domain. Fresh cache updates
are admitted only when every polygon is two-sided (no payload is written) or
no reaching light has the static bit (the payload is exactly constant one).
Fresh nonconstant directional caches keep `transparent-native-cache` refusal. Scoped fog or no fog
request, authored vertex normals and finite varying RGB use the exact native
arithmetic producer. The CPU runs the original transform, normal rotation,
model-needs and fog-factor/send code before queuing owned inputs. It performs
no admitted-model colour calculation or TL emission. Device capability publication
is atomic: renderer initialization must build both production polygon pipelines
before source admission. Mission loading also builds the scene pipelines that
draw the result, so the first blended model does not make the driver compile.
A graphics queue without compute support keeps counted native rendering too. A failed build retains counted native rendering.

Point/spot/multiple lights, tint, projected-light combinations and strips keep
`transparent-native-lighting` or `transparent-native-state` refusals. Production
unscoped fog uses the same authoritative CPU prelude as scoped fog; only the
standalone GPU fog diagnostic refuses an unscoped domain. Custom static-refresh hooks keep
`transparent-native-cache`; incompatible floating environments,
shadow receivers on mixed opaque ranges and custom fog senders keep
`transparent-native-state`. Out-of-contract numeric ranges keep
`transparent-native-arithmetic`. Nonfinite source colours keep
`transparent-vertex-colour`. Earlier whole-model material, opacity, texture,
priority and animation refusals still take precedence. A counted refusal is not
migration. Strict `gpu` accepts the same qualified variants as `partial` and
visibly rejects the remaining CPU work.

There is no GPU-to-CPU continuation dependency. Native CPU code produces camera
and normal buffers, directional full/reach state, fog factors and the conditional
device-fog send. Colour-free positional branches produce normal selectors,
shadow-count resets and the primitive/mask state. Uncut directional shading's
point slots are constant zero resets by native visible-polygon count; fog-only
draws preserve them, including a retained 0.375. All-positive-zero point arrays
are preserved by admitted clipping, including uniform tail fill and failed passes.
Position-only clipping first checks finite nonnegative perspective weights with
a sum at most 1.125 per side. Native depth cancellation can otherwise turn even
zero point slots into NaNs; that case and excessive finite amplification keep
`transparent-native-arithmetic` refusal before the CPU prelude or publication.
No colour or lighting attribute is evaluated by this check. Independent native
CPU clip oracles verify the admitted invariant. Clipped models with
any nonzero or negative-zero retained point slot are refused.

Darkness, fog/saturation, colour and polygon-normal scratch are dead after the
admitted producer; a later CPU polygon initializes each field it consumes. The
following real CPU draw is tested after poisoning those dead fields. A current native
cache remains an immutable input; its CPU payload and stamp are unchanged.
Stamp-only and constant-one refreshes are committed on the CPU without a
lighting or colour equation. A fresh nonconstant directional payload cannot be
declared dead: a later view may reuse it and recomputation can round differently.
That variant is refused before publication. The original native CPU route then
owns its bake and stamp. Raw GPU bake arithmetic remains separately diagnostic.
Point/spot stale vectors, extra records and mixed colours remain untouched.

Owned inputs are queued without flushing the current Scene. The renderer creates
the compute pipeline once, records each model's upload/dispatch and the final
compute-to-vertex/index barrier in that Scene's existing command buffer, before
its consuming draws. There is no per-model submission or alpha fence wait.
`[GPU_ALPHA] fence_waits=0 host_readbacks=0` is required in steady state; models
and batches count actual recorded work. Synchronous raw readback remains an
offline oracle only. Restoring producer `drain()` is a regression: it flushes
the Scene and ages the world shadow anchor before later world/status draws.

Each output has a device-local vertex/index lease. Native sorted packets retain
it across every flush, and each scene slot retains it until that slot's fence
retires, with scene overlap either off or on. Resize retains queued producer
canvas coordinates. Producer-thread packet destruction only enqueues retirement;
the renderer frees allocations and prunes expired weak registrations on its
serialized boundaries. Temporary unsubmitted allocations and partial pipeline
creation are cleaned up before propagating failure. Device teardown
invalidates outstanding leases and frees every registered allocation after GPU
completion. Lifetime fixtures cover distinct outputs, sorting, 18 flushes,
overlap off/on, resize, producer discard and externally retained teardown leases.

Coverage remains unknown/reactive rather than claiming opaque static or
rigid motion. Complete models are admitted before any queue/ordered-draw
insertion. The native 6,000-slot and
24,000-vertex budgets include CPU and GPU pieces together; capacity refusal is
counted as `transparent-queue-capacity`. A position-only native clip that cannot
fit the fixed scratch capacity is counted as `transparent-clip-capacity`.

Admitted type-4 models no longer contribute `texture-alpha-type` CPU census
entries. Other first refusals remain explicit, including `material-alpha` and
type 5, and type-4 records without the native alpha-image flag needed to
exclude projected-light strip side effects. `legacy`, `cpu-reference`, default selection and node-opacity admission
are unchanged. This is blended transparency, with no cutout threshold or new
depth-writing alpha contract. Live visibility, mission census gains, temporal
plane captures and gameplay timing remain separate validation.

`[GPU_TRANSPARENT] pieces=N` reports native sorted queue pieces actually emitted
into a Scene through the GPU packet path. Queue admission alone does not increment
it, and native CPU draws do not increment it. Live migration evidence must compare
this count as well as all CPU refusal reasons: replacing `texture-alpha-type` with
`transparent-native-lighting` establishes no migration. A visible-tree omission
control must reduce this counter before its exact GPU/reference image pair can
qualify as GPU type-4 coverage.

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

The authored `mw3ccvulkan_checks --sorted-alpha` fixture compares production
GPU queue packets with independently specified CPU TL state at every pixel
for 0/85/255 texels with lighting off and on and white/nonwhite diffuse.
An additional zero-tolerance comparison invokes all five real native draw-table
variants (textured, textured lit, textured vertex-lit, textured white, projected),
including native opacity/fog bytes, point-light rounding at fpu24/fpu53, fog
off/on and modern lighting enabled. Its GPU inputs are independently specified
packed constants; these checks qualify transport. The raw source qualification
below establishes the admitted lighting/fog variants separately. Non-model
white/projected producers remain CPU. Portable
producer tests verify their remaining source refusals and strict diagnostics.
The fixture also checks queue refusal before insertion, texture
release, an intermediate Scene flush and a resize before native emission.
`--geometry` includes it. Native CPU fixtures compare 512 key cases across
four rounding modes, clipping, strips, equal-key mixed queues, intermediate
transparent/overlay boundaries and interrupted flush cleanup.

For visibility evidence only, `MW34_DEBUG_ALPHA_HIDE=<texture-name>` omits a
named type-4 polygon in both native and GPU producers. It defaults to empty
and is never a gameplay/launcher option. The raw path retains model prelude and
cache inputs but skips that polygon's shade/clip work. A wholly omitted model
needs no GPU dispatch; its admitted constant-one cache update, CPU prelude and
colour-free selectors still execute. A nonconstant fresh-cache omission takes
the counted native cache route. `--native-alpha-omission`, with process-local
`MW34_DEBUG_ALPHA_HIDE=598-omission`, checks production continuation, exact constant-one cache commit,
fog, normal selectors, shadow counts and the native final fan primitive on both
transports. A changed pixel between normal and
omitted captures establishes actual contribution before a normal GPU versus
CPU-reference pair is accepted; a submission log alone does not establish
visibility. Live helpers require a complete source-bound offline manifest and
an explicit exclusive-GPU handoff through their guard.

### Native alpha arithmetic qualification

`--native-alpha-arithmetic` checks integer binary32/binary64 division,
integer binary32/binary64 square roots and the finite Windows UCRT `hypotf`
expression on the GPU. It requires Int64, Float64, RTE32/64, denormal preservation
and signed-zero/Inf/NaN preservation. The embedded-module check rejects missing
float controls, RelaxedPrecision, unprotected arithmetic, FMA, approximate division, square root,
length and normalization instructions. A narrowly scoped embedding step restores
the binary32 controls that glslang otherwise drops when both widths are declared.
It does not change arithmetic instructions. The fixture checks 50,049 original
arithmetic rows and 43,859 exact binary64 division rows.

The production contract is Windows x64, fixed fpu53, nearest/even and FTZ/DAZ off,
with finite native clip/projection bounds and packet validation. Production runs
the original native position/fog/normal prelude and uploads its authoritative
results (`native_inputs = 1`). Its only compute pipelines are the small and large
polygon passes: neither reaches `sphere`, `fog` or `nativeHypot`. A player's UCRT
file identity is therefore not a production admission condition.

The loaded UCRT SHA-256
`451c810612d344d6727d165bf859ac11b5519cd0b771d6adbad38abea30d06a2`
is required only by diagnostics that actually evaluate GPU `nativeHypot`: the
5985 arithmetic rows and raw, scoped GPU-fog initialization. Binary64-only 5986
rows and native-input packets do not require it. A different edition refuses
those diagnostics visibly; no cross-edition GPU-hypot equivalence is claimed.
The two production polygon pipelines are built at renderer start, and support
is published only after both succeed. A returned build error retains counted CPU
admission in partial mode and the ordinary strict refusal in gpu mode. Diagnostic
initialization/element pipelines and the serial oracle are built only on demand.

`--native-alpha` compares 340 cases with actual native `draw_model` TL bytes and
pixels, covering cloud phases, fresh bakes, vertex normals, varying RGB,
uniform-light index retention, automatic near cuts, canonical canvas scaling,
late fog colour sends and the 126.5 clip witness. Production partial/strict
admission is checked for the wait-free subset, including unchanged CPU cache
payload/stamp, dead-scratch poisoning and a following native CPU draw. Two
additional native pixel cases exercise constant-one and stamp-only refreshes;
fresh nonconstant caches must refuse atomically before the current-cache test. A batch
image witness records two distinct outputs in one Scene and requires zero alpha
waits/readbacks. Nonzero-point clipped production variants must refuse before publication.
A scoped-fog witness produces visibility byte 255 with binary64 hypot and 128
with the binary32 shortcut. Both DXGI and WSI exercise these checks and lifetime
fixtures under validation. Native-state continuation is checked separately from
output equality; exact TL bytes alone do not establish continuation correctness.

The check executable's `--alpha-review`, `--alpha-accounting` and
`--alpha-versions` selections reuse the review witnesses for focused negative
controls. They cover pre-restore admission state, pipeline failure, retained
texture versions, unused normal indices and packet capacity accounting. They
are diagnostic selections, not game options; the full matrix retains all cases.

The unscoped fog function still faults pipeline creation on the tested AMD
RX 9070: Vulkan 1.4.367, driver 2.0.424 (`0x008001A8`),
`amdvlk64.dll` 32.0.32031.5009. A predicated edge-band restructuring retained
valid SPIR-V and the arithmetic contract but still faulted. The diagnostic GPU
fog path still refuses unscoped fog; no driver workaround is claimed. Production
uses the original CPU factors for this case and no longer needs that shader-path
refusal. Its admission remains conditional on exact native output/state witnesses.

A CPU-only 30-present launch-camera inventory of C1M1, C2M1, C3M3 and T1M1
found directional static lighting or no lighting, clouds in C1M1/C2M1, scoped
fog or no effective fog, varying RGB in C1M1/C3M3 and near/screen clip candidates.
It found no reaching point/spot, tint or strip shading visits in that bounded sample. This is neither
a full-mission inventory nor live GPU migration evidence. Earlier material
refusals remain common, especially in the sampled T1M1 lit model, which also has
seven light-list entries in some visits. No new live
mission census, visibility, temporal or performance result is claimed.

Offline compilation and fixtures may run alongside other sessions' builds and
tests. Exclusive-machine admission belongs only to the live capture/timing guard;
it is not an offline build or test prerequisite.
