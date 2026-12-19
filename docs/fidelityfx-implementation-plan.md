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
| P2a | Camera history | Wired in development builds behind `MW34_TEMPORAL_INPUTS=1` ([#107](https://github.com/roswellien/CoreCriticalProject/issues/107)): each world walk inside `CoreState::frame`'s blended scope copies its effective camera, history completes once per drawn frame, main view and zoom window keep separate history, and transitions, pause, photo mode, Mech Lab and cuts reset it. Off by default, in package builds and in benchmarks. Live RX 9070 validation pending. |
| P2b | Jitter, sampled depth, camera motion for static scenery | Not implemented in MW3-RE. |
| P3 | Motion for moving geometry and effect masks | Not started. |
| P4-P6 | FSR dispatch, settings and deployment, frame generation | Not started; blocked on P1-P3. |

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
