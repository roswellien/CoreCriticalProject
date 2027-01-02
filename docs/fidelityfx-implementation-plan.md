# FidelityFX implementation plan (MW3-RE runtime)

First prepared October 29, 2026 for [issue #95](https://github.com/roswellien/CoreCriticalProject/issues/95).
Rewritten December 5, 2026 for the MW3-RE native runtime. The original plan
described the translated host under `tools/m4-crt-heap-carry/host/`, which
[#301](https://github.com/roswellien/CoreCriticalProject/issues/301) replaced.
Status: proposed sequence. No FSR runtime integration or performance result is
claimed. Source baseline: `main` at the 1.0.66-preview release
(`f84c4f5401e30e5cbd1bf6c30e75f6f56583133a`). Recheck the affected sources before
starting each implementation PR.

## Goal and scope

Add optional AMD FSR temporal upscaling and native-resolution anti-aliasing
(NativeAA) to the MW3-RE Core Critical Vulkan renderer, and later optional frame
generation. Preserve original simulation, guest ABI and FP behaviour, surface
contracts and stock content. Enhancements remain explicit settings under the
[faithful modernization strategy](faithful-modernization-plan.md).

Why it matters now:

- **Integrated GPUs.** On the AMD integrated GPU of the reference PC the game runs
  at 15-18 fps at 1080p and 1440p with full graphics (measured December 4, 2026),
  so upscaling has a real performance purpose there.
- **Image quality.** On the RX 9070 the game already runs above 100 fps with every
  pack and dynamic lighting on, so the gain there is NativeAA and FSR 4 quality
  compared with today's SSAA and FXAA.

The first playable deliverable is live native Training and one Instant Action map
with trustworthy temporal inputs, a sharp output-resolution HUD, and working Off,
NativeAA and Quality modes. Frame generation is a separate deliverable. DLSS and
DLAA ([#273](https://github.com/roswellien/CoreCriticalProject/issues/273)) reuse
the same inputs (P2-P3) and are out of scope here.

## What changed since the October plan

| Then (translated host) | Now (MW3-RE runtime) |
| --- | --- |
| Sources under `tools/m4-crt-heap-carry/host/` | Sources under `runtime/mw3-re/src/frontend/core_critical/` and `runtime/mw3-re/src/mech3/` |
| One draw per original frame | Fixed 1/30 s simulation steps; frames drawn between steps blend cameras and transforms ([#609](https://github.com/roswellien/CoreCriticalProject/pull/609), [#827](https://github.com/roswellien/CoreCriticalProject/pull/827)) and the zoom window ([#759](https://github.com/roswellien/CoreCriticalProject/pull/759)) |
| CPU-transformed TL geometry only | GPU geometry for opaque rigid models in `partial` and `gpu` modes, each draw carrying its model-to-camera and model-to-world matrices ([#786](https://github.com/roswellien/CoreCriticalProject/pull/786), [#790](https://github.com/roswellien/CoreCriticalProject/pull/790)) |
| Graphics on the guest thread | Optional render worker thread ([#253](https://github.com/roswellien/CoreCriticalProject/pull/253)) |
| Vulkan 1.0 requested | Vulkan 1.1 requested (`vk_scene.hpp`, `app.apiVersion`); headers moving to 1.4.357 ([#861](https://github.com/roswellien/CoreCriticalProject/pull/861)); a GPU capability check is being scoped |
| World/output separation (P1) and camera history (P2a) merged in the host ([#99](https://github.com/roswellien/CoreCriticalProject/issues/99), [#120](https://github.com/roswellien/CoreCriticalProject/pull/120)) | Carried over but **inactive**; see the next table |
| Static temporal inputs (P2b) in [#178](https://github.com/roswellien/CoreCriticalProject/pull/178) | Closed unmerged on November 12 for the cutover; its lessons carry into the native port |

## Where things stand in the current runtime

| Phase | Deliverable | Current runtime status |
| --- | --- | --- |
| P0 | SDK pin and device/context feasibility | Done for context creation ([#869](https://github.com/roswellien/CoreCriticalProject/issues/869)): every offered FSR provider creates a context on the renderer's own Vulkan 1.1 device on the RX 9070 and the integrated GPU, with no added feature. Results, the coverage table and baselines are in [the P0 results](fidelityfx-feasibility-mw3re.md). Dispatch requirements are still unknown until P4. |
| P1 | World at its own internal resolution, HUD at output resolution | Done in development builds behind `--cc-world-scale 50..100` ([#896](https://github.com/roswellien/CoreCriticalProject/issues/896), [#925](https://github.com/roswellien/CoreCriticalProject/issues/925)): in a mission the world, including the zoom window, is drawn at internal resolution and promoted once per frame in `Renderer::end_gameplay_world`, before the HUD; 100% is byte-identical to before. The unused coverage replay path was removed in [#983](https://github.com/roswellien/CoreCriticalProject/issues/983). See [world resolution](fidelityfx-world-resolution.md#one-promotion-per-frame-p1b-december-7-2026). |
| P2a | Camera history | Done in development builds behind `MW34_TEMPORAL_INPUTS=1` ([#107](https://github.com/roswellien/CoreCriticalProject/issues/107), merged in [#1117](https://github.com/roswellien/CoreCriticalProject/pull/1117)): each world walk inside `CoreState::frame`'s blended scope copies its effective camera, history completes once per drawn frame, main view and zoom window keep separate history, and transitions, pause, photo mode, Mech Lab and cuts reset it. Off by default and in benchmarks; package builds record it only while FSR is on. |
| P2b | Jitter, sampled depth, camera motion for static scenery | Done in development builds behind `MW34_TEMPORAL_INPUTS=1` and optional `MW34_TEMPORAL_JITTER=1` ([#107](https://github.com/roswellien/CoreCriticalProject/issues/107), merged in [#1198](https://github.com/roswellien/CoreCriticalProject/pull/1198)): authored analytic CPU/Vulkan checks pass, and live `c2m1` turn dumps showed 37-53% valid static scenery at ~57 px motion. FSR remains off with no player UI. |
| P3 | Motion for moving geometry and effect masks | P3a moving GPU-model motion (rigid native, rigid/skinned prepared `BWMESH4` batches, and rigid non-morphing/non-cycling POM under the current UV-only contract on the `native_geometry.vert` path in tracked main/zoom views) implemented in development builds behind `MW34_TEMPORAL_INPUTS=1` ([#1199](https://github.com/roswellien/CoreCriticalProject/issues/1199)); skinned/morph-capable/cycling POM, legacy GPU draws, and CPU-drawn or blended cockpit parts stay invalid. Live gameplay validation for P3a is not yet claimed. P3b: the reactive mask and the labelled resolve of upscaler inputs are implemented in the same development builds; motion for CPU/TL-transformed moving geometry and skinned/morph POM, sky motion and sun glare are not started. |
| P4 | FSR dispatch before the HUD | First development version behind `MW34_FSR=1`: FSR 4.1.2, or 3.1.6 where FSR 4 is not offered, upscales or anti-aliases the live world picture. See [P4 first dispatch](#p4-first-dispatch). |
| P5 | Settings and deployment | In progress, approved by the owner on 2027-01-01: see [P5 player settings](#p5-player-settings). |
| P6 | Frame generation | Not started; needs the owner's approval. |

## SDK choice

The FidelityFX SDK [2.4.0 release](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0)
has Vulkan parity for the relevant upscaling and frame-generation components: FSR
3.1.6 upscaling, ML upscaling (FSR 4) 4.1.2, and separate frame-generation and
swapchain versions. Recheck for a newer tag before P0.

Use the common [FSR API](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/getting-started/ffx-api.md).
Enumerate providers on the actual Vulkan device, query resource requirements for
the selected provider, and record the provider actually created. Never persist an
opaque provider ID across machines or driver changes.

FSR 3 is the broadly compatible path; FSR 4 (ML) only where the provider query and
validation support it (RDNA 4, such as the RX 9070). Keep the native-resolution
renderer available. Ray Regeneration and Radiance Cache stay out: the
[SDK limitations](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/readme.md)
say they do not support Vulkan.

## Ownership in the MW3-RE sources

Paths are under `runtime/mw3-re/src/` unless stated.

| Area | Sources | Responsibility in this plan |
| --- | --- | --- |
| Frame boundary and blending | `mech3/app_states.cpp` (`CoreState::frame`: `interp::apply`, `hud_draw_begin`, draw, `interp::restore`), `gamez/zclass/interp.cpp` | One temporal update per drawn frame, with the blended camera that frame used |
| Bridge and host frame | `frontend/core_critical/frame_renderer.cpp`, `frame_submission.inc`, `geometry_frame_adapter.inc` | Camera/view identity and per-model transforms into `Scene`; enabling P1 and P2 |
| Vulkan renderer | `frontend/core_critical/renderer/vk_scene.hpp`, `world_resolution_stage.inc`, `camera_history.hpp`, `renderer_bridge_config.hpp` | Device features, internal resolution, depth/motion/mask images, FSR dispatch and lifecycle |
| GPU geometry | `frontend/core_critical/renderer/geometry/`, `frontend/core_critical/prepared_draw.hpp`, `frontend/core_critical/prepared_gpu_adapter.inc` | Previous model-to-world per stable model identity |
| Shaders | `frontend/core_critical/shaders/` (`sun_scene.frag`, `sun_model.vert`, `sun_world.vert`, `sun_tl.vert`) and `frontend/core_critical/renderer/geometry/shaders/native_geometry.vert` | Jitter, velocity output, reactive/transparency masks |
| HUD and zoom window | `mech3/hud.cpp`, `mech3/app_hud.cpp` | HUD composed after reconstruction at output resolution |
| Launcher | `tools/mw3-remaster-launcher/GraphicsPreferencesPanel.xaml[.cs]`, planner in `tools/remaster-launcher/` | Capability-gated settings (P5) |

## Frame and resource contract

```mermaid
flowchart LR
    A[Fixed steps and blended draw] --> B[Main world and zoom pass at internal resolution]
    B --> C[Color, depth, motion and masks]
    C --> D[FSR reconstruction at output resolution]
    D --> E[Output-resolution 2D HUD]
    E --> F[Present]
    D --> G[Later: frame generation and pacing]
```

- **One temporal update per drawn frame.** With fixed steps, every presented frame
  is drawn at a blend `alpha` between the last two steps. That blended camera is
  the camera to record, and the previous drawn frame's blended camera is the
  history. Never advance history per EndScene, batch, auxiliary view or packet.
- **Per-view history.** The main view and the zoom window are separate views with
  separate cameras. Today the zoom window's 3D view is drawn as its own world pass
  (`zoom_pass`, `ProducerPurpose::WorldZoom` in `mech3/app_states.cpp`) before
  `end_gameplay_world()` and the HUD; only its border and reticle are 2D HUD. Either
  reconstruct it as a separate view with its own history, or render it at output
  resolution without FSR (see the open questions). Mech Lab, menus, cinematics and photo mode must not
  contaminate mission history. Reset on cuts, the zoom window opening, mission and
  load transitions, pause and resume, photo mode, size or provider changes, and
  any detected loss of valid history.
- **Three sizes.** Guest surface, internal world and output. Resident-target reads
  (`read_back()`, `hold_frame()`) and depth conversions keep their current behaviour; the FSR output is a host
  presentation image, not the authoritative guest target.
- **Inputs.** Sampled depth (declare orientation and projection), current-to-previous
  pixel motion, jitter with the SDK's convention, and reactive masks for
  transparent effects. Sky, alpha-tested foliage, smoke, muzzle flashes, water,
  animated textures and the sun glare get explicit treatment.
- **Jitter is host-only.** Gameplay, culling, input, the HUD and the guest camera
  stay unjittered.
- **Render thread.** Snapshots handed to the worker are owned copies; guest memory,
  callbacks and guest FP state stay off the worker, as with lighting settings today.

### P2b temporal inputs contract

- **Controls.** `MW34_TEMPORAL_INPUTS=0|1` (default 0) enables P2a/P2b temporal
  resources; `MW34_TEMPORAL_JITTER=0|1` (default 0) enables render-only Halton
  jitter and requires `MW34_TEMPORAL_INPUTS=1`. `MW34_TEMPORAL_DUMP=<frame>[,<frame>...]`
  (development-only, strict nonempty unsigned decimal `uint64` list of completed
  drawn camera history frames, `0` permitted; overflow, signs, whitespace, empty
  segments and trailing junk are rejected visibly) requests per-view diagnostic
  dumps and requires `MW34_TEMPORAL_INPUTS=1`. `MW34_TEMPORAL_DUMP_DIR=<path>`
  selects the output directory (defaulting to the process current working
  directory) and is captured only when `MW34_TEMPORAL_DUMP` is set. Malformed
  values and dependency violations fail visibly at startup. All temporal
  controls and dump settings are forced off in `MW3_PACKAGE_BUILD` and benchmark
  runs. When off, zero temporal images/pipelines are allocated and rendering is
  unchanged; when `MW34_TEMPORAL_DUMP` is unset, no dump readback, extra
  owner-mask transfer, or file output occurs.
- **Diagnostic dumps and logging.** For each requested completed drawn camera
  history frame (after `dispatch_temporal_motion()`), any view (`main` or
  `zoom`) whose current snapshot frame equals that completed frame writes 15
  files: `temporal-<frame>-<view>-{validity,motion,depth,reactive,fsr_motion}.{png,bin,json}`.
  Unrequested frames and stale views whose snapshot frame does not match are
  skipped; history-invalid frames still dump zero validity and zero motion.
  Raw `.bin` planes are little-endian IEEE 754 row-major floats with no padding:
  `depth` (`R32_SFLOAT`), `motion` (`RG32_SFLOAT`), and `validity` (`R32_SFLOAT`
  `0.0`/`1.0` converted from `VK_FORMAT_R8_UNORM`). PNG visualizations are
  encoded via SDL (`SDL_SavePNG`): `validity.png` (white valid, black invalid),
  `motion.png` (hue = direction, brightness = magnitude clamped at 16 px, black
  invalid), and `depth.png` (reversed depth clamped to `[0, 1]`). `depth` is
  explicitly the shared composited full-extent internal image
  (`depth_scope: shared_composited_full_extent`), while `validity` and `motion`
  isolate each view using the owner mask (`128`/`64` main, `255`/`192`/`32`
  zoom; the two P3b planes also show untrusted surfaces, code `0`, in the main
  view). Each
  sibling `.json` records `frame`, `view`, `plane`, `width`, `height`, `format`,
  `source_format`, `byte_order`, `depth_convention`, `depth_scope`,
  `view_isolation`, `jitter_x`, `jitter_y`, `jitter_phase`,
  `jitter_phase_count`, `history_pair_valid`, `reset_reason`, `valid_pixels`,
  `total_pixels`, `motion_mean_px`, `motion_max_px`, and (for motion)
  `motion_convention`. Each view dump emits one unthrottled info log line with
  per-view validity and Euclidean motion magnitude stats; effective jitter
  control state and phase sequence length are logged unthrottled on first
  observation (on or off) and whenever they change. Dump I/O and PNG failures
  surface visibly.
- **Jitter.** Render-only Halton(2, 3) centered at 0 in `[-0.5, +0.5)` internal
  pixel units, phase length `ceil(8 * (output_width / internal_width)^2)`.
  Applied via dynamic Vulkan viewport offset (`+jx, +jy`) to world rasterization
  only (never guest camera, culling, HUD, frontend canvas, readback scenes
  `readback_out = true`, poisoned frames, or full-screen passes). Readback
  exclusion also applies to ownership and lens-flare sky-depth replays; every
  jitter consumer receives the scene's explicit readback flag.
  P1's world boundary seals jitter and ownership even if a later overlay retains
  world producer metadata or has no sharp/HUD material hint.
  Advances once per completed drawn frame per view (main and zoom independently)
  and restarts at phase 0 on any reset or size change. Applied jitter is recorded
  in each `mw34::temporal::Snapshot`.
- **Mid-world promotion, duplicate walks, and camera epochs.** A mid-world
  promotion from reduced internal resolution to the output target while the
  temporal world is still open (`select_world_target(false)` before
  `end_gameplay_world()`) poisons the entire frame with `Reset::external_write`,
  stops jitter and temporal mask/depth capture for the remainder of the frame,
  and prevents completion from reseeding valid history (normal
  `end_gameplay_world()` promotion after the world closes is unaffected).
  `DrawnFrame::observe()` ignores auxiliary (`ProducerPurpose::Original`) walks,
  accepts an identical repeat of the same world-view role, and invalidates the
  frame with `Reset::ambiguous` on any semantic snapshot disagreement (identity,
  camera, inverse, projection, rect, or epoch). Camera and all 21 captured
  projection floats compare by bits, preserving signed zero, NaN payloads, and
  guest FP state; walk generation and draw-material fog are not camera identity.
  Native camera cut/incarnation
  epochs in `zcls::interp` draw from one process-wide monotonic counter that is
  never reset by `clear()` or `forget()` and advances only when camera history
  is enabled.
- **Depth.** Dedicated internal-resolution `VK_FORMAT_R32_SFLOAT` copy captured
  in `Renderer::end_gameplay_world()` before P1 promotion and before 2D HUD
  draws. D32 attachment floats transfer through a private buffer without
  quantization; this remains stable when the output depth is overwritten by HUD.
  Reversed depth `d = near_z / camera_z` (near = 1.0, infinity = 0.0,
  finite far depth = `near_z / far_clip`, without remapping it to zero).
  Finishes in `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`.
- **Motion and validity.** Internal-resolution `VK_FORMAT_R32G32_SFLOAT` motion
  (`prev_unjittered - curr_unjittered` in internal pixels, X right, Y down) and
  `VK_FORMAT_R8_UNORM` validity (`1.0` valid, `0.0` invalid), both finishing in
  `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`. Only final-depth samples owned by
  positively identified static native terrain/scenery (authored ZBD partition-cell
  rigid opaque subtrees marked at load time via `zcls::mark_world_static_scenery`
  and retired on any runtime transform/model/link/action mutation or moved
  ancestor, excluding wrapped cells, animated/sequence/horizon/fade/cutout/POM/
  runtime-linked/moving draws) with a valid two-frame camera pair for that view
  (main or zoom) are valid. Validity says that the motion of the surface owning
  the depth is trusted. Depth-writing unknown draws test against owner depth, so
  occluded ones do not wipe visible static foreground while visible ones
  invalidate their footprint. Blended draws that write no depth leave the surface
  behind them valid and are recorded in the P3b reactive mask instead.
  A private D32 depth replay and R8 ownership image track winning coverage;
  sampled actual depth must exactly equal replayed depth before an owner is
  admitted, so unsupported fragment-depth displacement cannot inherit a stale
  static label. Color-only clears (`flags & 1`) clear ownership and previous-world
  attachments over the cleared rects without altering ownership depth; depth
  clears (`flags & 2` with `has_depth`) clear ownership, previous-world, and
  ownership depth. Unknown alpha paths invalidate whole projected triangles rather
  than trusting their replayed discard. Under the current UV-only POM contract
  (`sun_scene.frag` / `parallax_material.glsl` only displaces UVs and never
  writes `gl_FragDepth`), POM depth is geometric: temporal ownership replay uses
  normal depth testing for all current POM draws, so occluded POM does not
  invalidate foreground draws while visible unsupported POM stays invalid. Any
  future true fragment-depth displacement must add matching depth/ownership
  reconstruction before admission (final D32 depth equality remains enforced).
  Conservative depth mismatches are invalid.
  Exact per-texel alpha/displacement transmittance masks and
  motion for CPU/TL-transformed geometry remain P3; FSR dispatch remains P4.
  Morph-capable models remain unknown even at factor zero; transient action,
  model-type and deformation rejection retires provenance until the next load.
  Models with cycling materials (`flags & 4` or non-null `material.cycle`) are
  conservatively rejected whole-model from both static scenery and P3a moving
  GPU-model temporal eligibility (only checked when temporal history or static
  analysis is active, leaving `raw_polygon_supported()` and default GPU rendering
  unchanged).
- **Completion and next stages.** Camera pairs and their drawn-frame clock roll
  back if temporal dispatch or a requested diagnostic dump fails; the same drawn
  frame can be retried after correcting the dump output path. Discontinuities
  first discovered at completion invalidate that frame and restart the next
  frame at phase 0; snapshots retain
  the jitter actually rasterized. P2b computes diagnostic motion at completion
  from pre-HUD depth. P4 must prepare those pairs and dispatch before world
  reconstruction/HUD, while retaining commit-on-success history semantics.
  The diagnostic motion plane deliberately carries no camera-only motion for
  invalid pixels; the P3b resolve writes that, labelled, to separate planes.

### P3a moving GPU-model motion contract

- **Source-backed geometry-mode coverage.** The modern GPU path (`gpu_vertices = true`,
  `native_geometry.vert` / `temporal_model.vert`) and the legacy prepared GPU path
  (`ModelInstance::world`, `world_scene.vert` / `sun_world.vert`) are distinct from CPU/TL fallbacks.
  Any path lacking a trustworthy previous pose or running on CPU/TL stays **INVALID**
  (`validity = 0`, `motion = 0`) — never camera-only or fabricated zero motion.

| Producer family | `legacy` (default) | `partial` / `gpu` | `cpu-reference` |
| --- | --- | --- | --- |
| World-view stock player/enemy mechs, limbs, torso and vehicles | CPU/TL (`gmod_draw.cpp` -> `TLVertex`); **P3a INVALID** (P3b) | Opaque rigid non-morphing non-scrolling models (including rigid POM under the current UV-only contract) passing `source_supported` & `far_plane_safe` -> **GPU (`submit_model_geometry`) -> P3a supported** under tracked main/zoom views (static POM stays excluded from static camera-only and may receive object motion when it has honest object identity). Light-bearing, morph-capable, transparent, UV-scrolling, or far-plane-failing models fall back to CPU/TL in `partial` (throw in `gpu`) -> **INVALID** | CPU/TL (`emit_reference_geometry`); **P3a INVALID** |
| Prepared / MW5 / updated packs (rigid & skinned `BWMESH4`) | Unclipped rigid batches use legacy GPU `ModelInstance::world` (`world_scene.vert`/`sun_world.vert` via `prepare_draw`, explicitly **P3a INVALID** — not implemented in P3a); clipped or `BWMESH4` skinned batches fall back to CPU/TL (**P3a INVALID**) | Opaque non-POM batches (both rigid and GPU-skinned `BWMESH4` bone palettes) and rigid non-morphing/non-cycling POM batches under the current UV-only contract -> **GPU (`emit_gpu_prepared`) -> P3a supported**. Blended/fading (`opacity < 1` or `texture_alpha`) and skinned, morph-capable, or cycling POM batches stay **INVALID** (P3b) | CPU/TL (`emit_reference_geometry`); **P3a INVALID** |
| First-person torso/arms and native/HD cockpit subtree | Native cockpit CPU/TL (`wants_prepared_cockpit` false); prepared player parts can use the legacy rigid GPU path. **P3a INVALID** | Eligible native parts and prepared HD cockpit batches can be **GPU-drawn**, including opaque body/screens and blended glass/decals. Opaque rigid models and batches have motion through the main-camera pass described below; blended and CPU/TL draws stay **INVALID** | CPU/TL (`emit_reference_geometry`); **P3a INVALID** |

  `legacy` is the geometry default. The renderer constructor still enables its
  older GPU model path when prepared models are installed (`!prepared_.empty()`),
  independently of `RendererBridgeConfig::gpu_models`; default geometry therefore
  does not imply every prepared replacement is CPU/TL.

  `GameEngine::view_draw_node()` calls the three-argument `render_subtree()`, which
  forces `ProducerPurpose::Original`; unlike `render_world()`, it supplies no drawn
  camera snapshot. These cockpit/first-person passes do not inherit the main
  camera's history by themselves. `view_draw_node()` marks its pass with
  `Render3D::set_main_camera_pass()`, and the contract for such a pass is: its draws get the
  main view's jitter; a model's pose is recorded relative to the camera
  (`ModelObjectKey::camera_space`), because world coordinates round too coarsely this close to
  the eye; and a model gets motion only if its projection equals the main view's in that frame.

- **Controls and off-path guarantee.** Development-only behind `MW34_TEMPORAL_INPUTS=1`
  (forced off in `MW3_PACKAGE_BUILD` and benchmarks). When off, zero temporal shaders,
  images, buffers, or per-draw identity allocations occur, existing renderer eligibility
  fields (including `ModelDrawContext::morphing`) are untouched, and rendering is
  byte-identical.
- **Stable identity and lifecycle.** `mw34::temporal::ModelHistory` (owned by
  `mw34::vkscene::Renderer` alongside `camera_history`) keys moving GPU models by
  `ModelObjectKey`: view role (`0` MainWorld / `1` WorldZoom), producer kind, node
  address, monotonic `Node::fixture_life` and `Node::serial`, `FixtureNodeProof`
  `source_revision` and `load_epoch`/`pool_epoch`, `ModelGeometry` key/hash,
  model/batch pointer, range/batch sub-index, and prepared skin key (`prepared_skin_index`
  + texture identity) — never draw order or raw pointer alone. Snapshots copy owned
  `model_to_world` rows and (when skinned) the full `Bone` palette from `CoreState::frame`'s
  interpolated pose. History commits once per drawn frame only on successful
  `complete_drawn_camera_frame()` (rolling back on failure/retry). First spawn,
  despawn/reappearance, node-slot reuse, geometry/damage/LOD/model swaps, prepared
  skin swaps, ambiguous same-key differing poses in one frame, transitions/loads,
  resizes, and camera resets all invalidate to `0` (one-frame invalid on live swaps,
  then valid on the following continuous frame).
- **Per-pixel motion and ownership.** The temporal mask replay pass adds a dedicated
  `R32G32B32A32_SFLOAT` previous-world attachment (`temporal_prev_pos_`) and dedicated
  `temporal_model.vert` + `temporal_object_mask_frag` pipelines (created only when
  `MW34_TEMPORAL_INPUTS=1` and `use_native_geometry` is enabled). `temporal_model.vert`
  reproduces `native_geometry.vert`'s exact `gl_Position` and `gl_ClipDistance` while
  exporting perspective-correct `prevWorldPos = prevModelToWorld * prevBones[bone] * pos`.
  Winning moving GPU models write owner `64/255` (MainWorld) or `192/255` (WorldZoom)
  alongside P2b's `128/255` and `255/255` static scenery codes into the same D32-tested
  ownership pass. `temporal_motion.comp` enforces exact D32 depth equality against
  captured `temporal_depth_` and projects `prevWorldPos` through `prev_world_to_camera`
  and `prev_proj` to compute `prev_unjittered - curr_unjittered` in internal pixels.
  Under the current UV-only POM contract (`sun_scene.frag` / `parallax_material.glsl`
  never writes `gl_FragDepth`), rigid POM shares exact geometric depth and
  `prevModel * inverse(currModel) * currWorld` motion, while unsupported POM
  (skinned, morph-capable, cycling, legacy/TL) uses normal depth testing so
  visible coverage stays invalid without invalidating foreground it is occluded
  behind; any future true fragment-depth displacement requires matching
  depth/ownership reconstruction before admission. Every admitted moving GPU draw
  (rigid, skinned and rigid POM) carries a flat exact-float per-frame object ID
  (`prevWorldPos.w >= 2`) validated at motion compute dispatch against `ModelHistory`
  pending unambiguous state across all scene flushes in the drawn frame, so later
  hidden or multi-flush same-key conflicts reject only the affected object's pixels
  without disturbing unrelated draws.
  Unknown foreground draws that write depth invalidate the moving pixels they cover,
  effects that write no depth do not (see P3b);
  occluded background draws do not disturb visible moving pixels. Main and zoom
  views stay independent; photo mode, Mech Lab, menus, and cuts reset history. Live
  gameplay validation for P3a is not yet claimed.

### P3b reactive mask and upscaler-input resolve

Same development-only switch as P2b and P3a. Nothing consumes these planes yet.

- **Reactive pass.** After each ownership replay, a second render pass replays the
  blended world draws (including `native_alpha` packets) into one `R8_UNORM` target
  with MAX blending, tested against the finished owner depth without writing it. It
  is a separate pass because `independentBlend` is not enabled. The mask clears every
  frame and follows colour clears.
- **Coverage.** Alpha blending gives the source alpha; additive, brightening and
  subtracting draws give their largest colour channel; multiplying draws give one
  minus their smallest channel; missile exhaust, blasts, falling rain, single rain
  splashes and lightning bolts give vertex alpha, because this pass does not evaluate the shape that the colour shader draws
  from UVs or an explosion sheet. Fire and exhaust keep vertex alpha at 1 and fade
  through colour, so their whole square stays at the cap until they end. Values stop at
  `230/255` (0.9). Soft edges are ignored and an effect later covered by an opaque draw
  stays marked; both can only make the mask too strong. Fog is ignored too: it changes
  colour, not alpha. It could add light to additive and multiplying draws, but the game
  turns fog off for those.
- **Resolve.** `temporal_motion.comp` writes `fsr_motion` (`R32G32_SFLOAT`),
  `fsr_reactive` (`R8_UNORM`) and a fallback reason. A valid pixel keeps its motion and
  mask. An invalid pixel gets camera motion from its depth and `230/255`; without a
  camera pair or usable depth it gets zero motion and `230/255`. Validity and the
  diagnostic motion plane stay zero for it. Camera motion is wrong for a surface that
  moves by itself, which is why every such pixel carries a reason: 1 unknown owner,
  2 depth mismatch, 3 object history, 4 projection, 5 no camera pair, 6 unusable depth.
- **Zoom view.** Owner code `32/255` marks a zoom surface without trusted motion, so
  its fallback uses the zoom camera.
- **Reset.** `reset_required` is set per view when the frame has no usable camera pair,
  and for both views until the first resolve after the targets are created or destroyed.
- **Dump.** `MW34_TEMPORAL_DUMP` also writes `reactive` (the resolved mask) and
  `fsr_motion` per view, 15 files instead of 9, and counts fallback pixels by reason.
- **Known gaps.** The full-screen rain passes (wet screen, effects reflection, canopy
  glass) and the flat rain patches on the ground are not marked, because their vertex
  alpha would mark far more pixels than they change. Blended draws that write depth
  stay invalid. That includes projected shadows, the game's only multiplying draws:
  they repeat the ground polygon at its own depth, so the whole polygon loses its
  trusted motion and resolves to camera motion and `230/255`, not only the dark part.
  Sun glare, sky motion, motion for CPU/TL-transformed models and preparing these
  inputs before the HUD are later work.
- **Sky.** The sky dome has a finite depth and no trusted owner. Up to the far clip it
  gets camera motion, including the camera's translation (reason 1); beyond the far
  clip it gets zero motion (reason 4). Both are `230/255`. Only a pixel where nothing
  was drawn has no depth (reason 6). The far clip is the camera's authored one (800 m
  for the player) or the requested view distance when that is larger (1200, 1600, 2400
  or 3200 m). In the earlier `c2m1` dumps, taken at 1200 m, the sky lies between about
  730 and 1,740 m (near plane 0.1), and 12-18% of all pixels are beyond the clip. So at
  800, 1200 and 1600 m the clip cuts through that sky, and a moving camera gives a seam
  between camera motion and zero motion. At 2400 and 3200 m the whole sky is inside.
  Other missions were not measured.

### P4 first dispatch

The development switch, which stays beside the player settings. Configure with `-DMW3_FIDELITYFX_SDK_DIR=<Kits/FidelityFX>` and start
the game with `MW34_FSR=1 --cc-aa off`. It switches on temporal inputs and jitter.
`--cc-world-scale` chooses the mode: 67 is about Quality, 100 is anti-aliasing only. Package
builds and benchmark runs ignore it, and a build without the SDK refuses to start with it.

- **Order.** `end_gameplay_world()` receives the frame's camera packet, captures depth, resolves
  motion on a copy of the camera history, copies the world colour, promotes the world as usual,
  then replaces the output colour with the FSR result. The HUD is drawn afterwards. The real
  history is still completed after the HUD; if that gives another reset reason, motion is
  resolved again and FSR restarts on the next frame.
- **Provider.** FSR 4.1.2 runs where the SDK offers it (RX 9070), FSR 3.1.6 everywhere else;
  the log names the one in use. In matched walking cockpit pictures FSR 4 kept more ground detail.
  `MW34_FSR_VERSION=3` or `4` forces one, and a forced version that is missing stops the start.
  FSR 4 needs an exposure, which the SDK measures itself, and takes no reactive mask, so how it
  treats blended effects has to be judged in combat pictures.
- **Inputs.** sRGB-coded colour, `near / view depth`, the P3b motion (render pixels, previous
  minus current, Y down) and the P3b reactive mask. FSR's jitter convention equals ours.
- **FSR 4 device.** The SDK offers FSR 4 by GPU and never checks what the device enabled. Its
  shaders need Vulkan 1.3, 8-bit floats, cooperative matrices and nine smaller features
  (`fsr4_device_features.hpp`); a GPU that lacks one gets FSR 3.1. What the validation layer
  still reports comes from the SDK's own shaders: they use `SPV_NV_cooperative_matrix2`, which
  AMD's driver does not list, store an image handle, and write three components to
  four-component images.
- **Device.** The FSR shaders declare more than context creation showed in P0:
  `shaderInt16` and `VK_KHR_compute_shader_derivatives`. Both, and storage images without
  declared formats, are enabled only with `MW34_FSR=1`, which fails visibly without them. The
  validation layer then reports no errors; it still warns that the SDK's own internal images
  do not match the formats its shaders declare.
- **Check.** `mw3ccvulkan_checks --fsr-upscale` measures the finished picture against stripes
  whose exact coverage is known, still and panning, at 67% and 100%. A wrong jitter or motion
  sign makes it fail.
- **Texture detail.** World samplers get AMD's mip bias, `log2(render / output) - 1`, only with
  FSR. GPU-drawn world geometry (`partial`, `gpu`) never asked for mip levels or anisotropic
  filtering, so distant ground sparkled and FSR averaged the sparkle into blur. It now does, with
  or without FSR. FSR's own sharpening is 0.5 when the world is enlarged and off at 100%;
  `MW34_FSR_SHARPNESS` (0 to 1) overrides both.
- **Not done.** A check that fails when GPU-drawn geometry loses its filtering, CPU-drawn object
  motion, a live check of cockpit motion, sky motion, sun flares, live play on the integrated
  GPU, and finding out why FSR makes frames slower than FXAA on the RX 9070.
- **Zoom window.** FSR is told one jitter for the whole picture, so with FSR on the zoom window
  uses the main view's.

### P5 player settings

The player's choice reaches the game as ordinary options. The launcher's Graphics tab, which
passes them, is a separate PR
([#1456](https://github.com/roswellien/CoreCriticalProject/pull/1456)).

| Option | Values |
| --- | --- |
| `--cc-upscaler` | `off` (default) or `fsr` |
| `--cc-upscale-mode` | `native` 100%, `quality` 67%, `balanced` 59%, `performance` 50% of each dimension |
| `--cc-upscale-sharpness` | `auto`, or 0 to 100 percent |
| `--cc-fsr-version` | `auto`, or `3` to keep to FSR 3.1 |

- **Fallback.** The game tries FSR while it starts: device features, AMD's files and one context,
  which builds AMD's shaders. If any of that fails, it logs the reason and starts with the
  player's `--cc-aa` choice at full resolution. If FSR fails later, for example for lack of
  video memory, that mission goes on at full resolution without anti-aliasing, and the next one
  uses `--cc-aa`. `MW34_FSR=1` stays strict and stops the game in both cases.
- **Files.** A packaged game reads the two DLLs from `resources/fidelityfx/` and checks their
  SHA-256 before loading them. It does not check the signature, because that needs the network
  to ask about revoked certificates.
- **Capability.** The runtime declares `fsr-upscaling` v1 only when the game was built with the
  SDK and the DLLs are staged. The launcher disables its settings without it.
- **Camera history** is recorded in packaged builds only while FSR is on.
- **Not done.** The player is not told on screen about a fallback; only the log says it. Photo
  mode, Mech Lab and 3D menus have no camera history, so they are drawn at full resolution
  without any anti-aliasing while FSR is on.

## Ordered implementation PRs

Each row is a bounded task with its own issue, branch and PR against `develop`.

| Phase | Deliverable | Depends on | Completion evidence |
| --- | --- | --- | --- |
| P0 | Pin the SDK; prove context creation on MW3-RE's device; map the frame boundary and every producer's temporal coverage | GPU capability check | Probe log on the RX 9070 and the integrated GPU, a coverage table per producer, baseline timings |
| P1 | Re-enable internal world resolution with the HUD at output resolution | P0 | Tint/coverage-replay conflict fixed (a separate tint field, or tinted draws kept out of replay); Training, Instant Action and menu/Lab transitions match at 100%; reduced scales render correctly |
| P2 | Camera history wired to the blended drawn camera; jitter; sampled depth; camera motion for static scenery ([#107](https://github.com/roswellien/CoreCriticalProject/issues/107)) | P1 | Analytic projection/depth checks; live pan, turn and near-plane captures at 30 and 120+ fps; history resets on cuts and the zoom window |
| P3 | Motion for moving geometry: GPU models first (previous model-to-world per stable identity), then CPU/TL-transformed parts, limbs, damage/LOD swaps and projectiles; reactive masks for effects | P2 | Moving mechs, torso twist, limbs, damage and LOD transitions and particles checked in live scenes; no fabricated zero motion |
| P4 | FSR dispatch before the HUD (NativeAA and Quality first) | P0-P3 | Playtests per mode, Off restoration, resource validation, measured cost on the RX 9070 and the integrated GPU |
| P5 | Settings and deployment | P4 | Capability-gated launcher settings, unsupported/missing-provider behaviour, install/update/rollback |
| P6 | Optional frame generation | P4-P5 plus a timing review | Presentation/threading lifecycle, latency, HUD and simulation checks on supported hardware |

### P0

1. Record the runtime SHA, GPU and driver, resolution, settings and packs. Reuse the
   existing frame-time counters (`--frame-times`).
2. For each producer (legacy TL, `partial`/`gpu` GPU models, `cpu-reference`,
   prepared fixtures, sky and horizon band, billboards and particles, cockpit, HUD,
   zoom window), record whether a camera, stable identity, previous pose and
   transparency information exist, and where missing data can be recovered.
3. Pin the SDK tag to its commit and the minimal signed distribution to its URL and
   SHA-256; record the consumed headers, libraries and DLLs and their licences.
4. Choose the Vulkan version, features, extensions and queues from the SDK's actual
   requirements together with the GPU capability check. Optional FSR negotiation
   must not raise the baseline requirement on unsupported devices.

**Gate:** if temporal coverage cannot be recovered faithfully for a producer, keep
FSR experimental and file a specific recovery task. Never present zero vectors for
moving opaque geometry.

### P1-P3

- Fix the coverage-replay conflict first, then validate world/output separation with
  FSR off and a simple diagnostic scale. Preserve native-resolution HUD text,
  reticles, panels, fades, colour keys, the zoom window and guest-written surfaces.
- Wire `camera_history.hpp` to the drawn frame inside `CoreState::frame`'s blended
  scope, reusing its identity and reset rules and the lessons recorded on #178.
  Capture the blended camera before `interp::restore()` puts back the exact state.
- GPU models: key previous transforms by a stable model identity (node, model,
  generation), never draw order. Invalidate on spawn and despawn, pointer reuse,
  geometry, damage and LOD changes, and load. CPU-clipped geometry keeps clip
  interpolation for previous positions.
- Tests: extend `adapter_checks.cpp` (`mw3ccvulkan_checks`) and `mw3tests` where their
  setup fits. A temporal math check must catch wrong sign or scale, jitter
  contamination, projection mismatch and history reuse, each shown failing first.
  Inspect velocity, depth and mask views in live Training as well as fixtures.

### P4-P5

Encapsulate context creation, queries, dispatch, reset and destruction in one small
renderer component; check every return code; wait for in-flight use before resize
or destruction. Start with NativeAA and Quality, replace FXAA on the FSR path, and
avoid stacking sharpening. Verify exposure and mip bias against the game's actual
presentation with dynamic lighting on and off, in both HDR and SDR. The default
stays Off until the owner approves otherwise. Ship only the required signed
components and their notices; keep originals and generated game code out of Git.

### P6

Use the SDK's frame-generation and Vulkan swapchain integration. HUD composition
must use host-owned images; never re-run guest drawing or simulation for a
generated frame. Keep real-frame identity separate from generated presents, and
report real, simulated (30 Hz) and displayed rates separately.

## Validation and release gates

| Scenario | Required observation |
| --- | --- |
| Off | Matched camera/state comparison with today's renderer; no gameplay, surface, HUD or presentation change |
| NativeAA and Quality in Training and Instant Action | Correct motion when walking and twisting the torso, stable terrain and thin detail, no ghost trails, a crisp HUD |
| Fixed-step blending | Smooth results at 30, 60 and 144+ fps; no history jump at step boundaries |
| Effects | Smoke, weapons, water, the sun glare, articulated/damaged/LOD-switched mechs |
| Transitions | Menu, Mech Lab, mission start, zoom window, photo mode, pause, resize, quit |
| Hardware | RX 9070 (FSR 4 and FSR 3), the integrated GPU (FSR 3 and the performance gain), and a missing/unsupported configuration |
| Deployment | Clean install, update, missing/tampered dependency rejection, rollback to native rendering |

Compare identical scenes at output resolution with Off, NativeAA and Quality, and
record CPU and GPU time, FSR cost, frame-time percentiles and peak GPU memory after
warmup. Releases follow the normal `develop` to `main` process and the
[release filenames](release-filenames.md); this plan assigns no release version.

## Open questions

- Which producers need extra previous-pose capture beyond GPU models?
- Should the zoom window's 3D pass be reconstructed as a separate view with its own
  history, or rendered at output resolution without FSR? If reconstructed, how should
  its history behave while it opens and closes (its size blends over several frames)?
- What is the world colour and exposure contract with hemisphere lighting, the sun
  glare and HDR?
- Does the integrated GPU have the budget for FSR 3 at 1080p, and does it gain more
  than it costs?
