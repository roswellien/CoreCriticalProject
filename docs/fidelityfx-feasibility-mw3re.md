# FidelityFX P0 results for the MW3-RE runtime

Recorded December 5-6, 2026 for
[issue #869](https://github.com/roswellien/CoreCriticalProject/issues/869), phase P0
of the [FidelityFX implementation plan](fidelityfx-implementation-plan.md). It
replaces the October [host-era feasibility record](fidelityfx-feasibility-2026-10-29.md)
for today's runtime; that record stays as history.

**What this shows:** FSR upscaler contexts can be created and destroyed on the
Vulkan device the MW3-RE renderer creates, on both reference GPUs, with no change
to that device.

**What this does not show:** no image was dispatched through FSR, nothing was
presented, and no FSR image-quality or performance result exists. `mw3.exe` does
not load FSR. Context creation succeeding does not prove dispatch will; P4 must
recheck the device when it submits real work.

## Setup

| Item | Value |
| --- | --- |
| Runtime source | `develop` at `0eeb5e14` plus this change (the probe lives only in `mw3ccvulkan_checks`) |
| Toolchain | LLVM 21.1.8 `clang-cl`, Ninja, Vulkan-Headers 1.4.321 |
| GPU 1 | AMD Radeon RX 9070, vendor/device `1002:7550`, Windows driver 32.0.32029.2010, Vulkan 1.4.359 |
| GPU 2 | AMD Radeon(TM) Graphics (integrated), `1002:13c0`, Windows driver 32.0.21045.29003, Vulkan 1.4.315 |
| SDK | FidelityFX SDK 2.4.0, commit `7539ae8b6568ad29ed78a753404351daf3b5cca7` (newest release on December 5, 2026) |

### SDK pin and licences

The [pin record](../tools/fidelityfx-probe/dependencies.json) holds the source
archive URL, its SHA-256 and the SHA-256 of each consumed file. The archive
downloaded on December 5, 2026 (254,235,565 bytes) matched its pin, and so did all
seven files. Nothing from the SDK is committed or packaged.

| Consumed file (under `Kits/FidelityFX/`) | Used for |
| --- | --- |
| `api/include/ffx_api.h`, `api/include/ffx_api_types.h`, `api/include/vk/ffx_api_vk.h`, `upscalers/include/ffx_upscale.h` | Compiling the probe |
| `signedbin/amd_fidelityfx_loader_vk.dll`, `signedbin/amd_fidelityfx_upscaler_vk.dll` | Loaded at run time from the local SDK folder |
| `docs/license.md` | Licence terms |

The SDK's `docs/license.md` puts the SDK under two sets of terms. All seven files
above are in its list of files under the permissive (MIT-style) terms, and the
four headers carry that notice themselves. The remaining SDK files, which this
project does not use, fall under terms that allow redistribution in binary form
only. Shipping the DLLs (P5) must include AMD's copyright and permission notice.
Both DLLs carry valid Authenticode signatures.

## The probe

`mw3ccvulkan_checks --fsr-probe <sdk folder> <pin file>` is built only when CMake
is given `MW3_FIDELITYFX_SDK_DIR`
([how to run it](../tools/fidelityfx-probe/README.md)). It:

1. requires the SDK folder to be the one it was compiled against, opens both DLLs
   so that no other program can change them while it runs, checks every pinned
   SDK file's SHA-256 and both DLL signatures, and stops if an
   `amd_fidelityfx_*.dll` sits beside the executable. It then loads the verified
   upscaler DLL itself by full path before any SDK call, so the SDK's loader
   cannot pick another copy, and unloads the SDK before each renderer's device is
   destroyed;
2. constructs the renderer offscreen in two configurations and takes the device it
   created, together with the features and extensions the renderer recorded when
   it created that device;
3. lists the upscaler providers on that device and, for each, queries its resource
   requirements, creates a context (1280x720 to 1920x1080, auto exposure, as in
   October), confirms which provider was created, reads its memory use and
   destroys it.

| Configuration | Renderer settings | Features the renderer enabled |
| --- | --- | --- |
| `minimal` | RGBA8 target, everything else default | none |
| `game-full` | GPU geometry, 16x anisotropic filtering, lens flare | `samplerAnisotropy`, `shaderClipDistance` |

In both, the renderer asked for a Vulkan 1.1 instance and enabled the same five
extensions: `VK_EXT_device_fault`, `VK_EXT_memory_budget`,
`VK_KHR_external_memory_win32`, `VK_KHR_win32_keyed_mutex` (the default DXGI
presentation bridge) and `VK_KHR_swapchain`. The queue family supports graphics,
compute and transfer. Exclusive fullscreen and the native-surface path add
presentation extensions the probe did not exercise.

## Probe results

Every provider the SDK offered was created and destroyed on the renderer's own
device, in both configurations, on both GPUs. Results were identical between
`minimal` and `game-full`.

| GPU | Provider | Created on the game's device | Required / optional resource bits | Context memory (bytes) |
| --- | --- | --- | --- | --- |
| RX 9070 | FSR 4.1.2 | yes | 15 / 0 | 80,140,928 |
| RX 9070 | FSR 3.1.6 | yes | 15 / 48 | 77,841,664 |
| RX 9070 | FSR 2.3.4 | yes | 15 / 48 | 117,638,912 |
| Integrated | FSR 3.1.6 | yes | 15 / 48 | 78,130,592 |
| Integrated | FSR 2.3.4 | yes | 15 / 48 | 118,076,400 |

FSR 4 was not offered on the integrated GPU. In the pinned header, resource bits
15 are colour, depth, motion vectors and exposure; bits 48 are the reactive and
transparency-and-composition masks. Contexts used auto exposure. The memory figure
is the SDK's own report for one context at this size, not the game's total.

Failure cases, each run and seen to exit with code 1:

| Case | Message |
| --- | --- |
| Built without the SDK | `mw3ccvulkan_checks was built without the FidelityFX SDK; configure with -DMW3_FIDELITYFX_SDK_DIR=<Kits/FidelityFX>` |
| SDK folder missing, or not the folder the probe was compiled against | `FSR probe was compiled against SDK folder ... but asked to verify another SDK folder` |
| Pin file missing | `Cannot open FSR pin file` |
| One header changed by a byte | `SDK SHA-256 mismatch: api/include/ffx_api.h` |
| DLL changed inside its signed content, pins edited to match | `SDK signature verification failed ... status=0x80096010` |
| SDK DLL beside the executable | `Unchecked SDK DLL beside executable` |
| An SDK DLL open for writing in another program | `Cannot lock FSR SDK file` |
| Upscaler DLL loaded is not the verified file (shown with a deliberately wrong expected path in a local build) | `FSR SDK module mismatch` |
| Device filter matching no GPU | `Vulkan scene renderer: no graphics device` |

## What FSR needs from the device

This section is input for the GPU capability check.

- **Context creation needs nothing the game does not already request.** A Vulkan
  1.1 instance, a device with no optional core features, and one queue that does
  graphics and compute were enough for FSR 2.3.4, 3.1.6 and 4.1.2.
- The October probe's Vulkan 1.3 device with every core feature enabled was
  therefore far more than context creation needs. Because nothing was missing,
  the planned search for a smallest working profile was dropped (owner's
  decision, December 5, 2026): there is no profile smaller than "no features".
- **Still unknown:** what dispatch needs. Nothing here measured it. P4 must run a real dispatch with the
  validation layer on this same device before any requirement is written down.
  Until then, FSR adds no requirement to the capability check.
- FSR 4 availability is decided by the SDK per device at run time. The provider
  list must be queried each run, never stored.

## Temporal coverage by producer

What each source of world pixels can supply today. "Producer view" is the
`ProducerView` record every draw carries (`platform/producer_view.h`): the camera
and projection in force when the draw was queued, the view's purpose (`MainWorld`
or `WorldZoom`), viewport rectangles, a producer generation and a mission epoch.
Paths are under `runtime/mw3-re/src/`. This table comes from reading the sources,
not from captured frames.

| Producer | Camera for the draw | Stable identity across frames | Previous pose | Transparency information | Where missing data can be recovered |
| --- | --- | --- | --- | --- | --- |
| Legacy CPU-transformed (TL) geometry (`frontend/core_critical/frame_renderer.cpp`, draw submission) | Producer view on every draw. A world-space view (`sun_tl`) is attached only when dynamic lighting is on, the draw is neither blended nor a multiply pass, and its texture carries a surface key from the current load group | None: vertices arrive already projected to the screen, and draws are merged by state | None | Blend, multiply and depth-write state in the draw's pipeline key | Static scenery: camera-only motion from depth and the producer view, attached regardless of lighting. Moving objects: the model scope's `node` pointer (below) must be carried onto the draw; otherwise mark the pixels as having no valid motion |
| GPU models in `partial` and `gpu` modes (`frontend/core_critical/geometry_frame_adapter.inc`) | Model-to-camera and model-to-world per draw; the scene's world-to-camera when the producer supplies it | The geometry resource is stable. The model scope carries a `node` pointer (`platform/render3d.h`, `ModelDrawContext`), but it is borrowed for the call and not stored on the draw | None stored | Not applicable: a model takes this path only when it is `ordinary`, not `morphing`, not `overlay`, has `opacity == 1` and has no prepared (replacement) binding | Keep the previous model-to-world per node, with a generation counter so a reused pointer is never mistaken for the same object. This is P3's first target |
| `cpu-reference` mode (`frontend/core_critical/geometry_reference_adapter.inc`) | Same model scope as GPU models, then emitted as TL draws | Same as GPU models at the point of submission; lost once emitted as TL | None | As legacy TL | As GPU models, captured before the TL emission |
| Prepared (replacement) mech parts and fixtures (`frontend/core_critical/prepared_gpu_adapter.inc`) | Model-to-camera and model-to-world per part; world-to-camera when supplied | Part batches belong to a prepared model; draws are flagged `prepared_model`. No per-instance key is stored on the draw | None stored | Alpha comes from the staged diffuse texture | Key previous transforms by mech instance and part; reset on damage and level-of-detail swaps |
| Sky and horizon band (`frontend/core_critical/frame_renderer.cpp`, `frontend/core_critical/renderer/range_backdrop.inc`) | Producer view; a sky view is attached only when dynamic lighting is on. One backdrop is kept per view purpose | The `native_sky` flag and the view purpose | Not needed: the sky is at infinite distance, so its motion follows from camera rotation alone | Opaque | Compute sky motion from the previous and current camera rotation per view; attach the view regardless of lighting |
| Billboards, particles, smoke and weapon effects (emitted as blended TL draws) | Producer view | None | None | Blend state marks them; there is no separate effect mask | No motion vectors. Write them into the reactive and transparency masks from blend state (P3) |
| Cockpit (drawn in passes of its own inside the main view, `mech3/app_states.cpp`, `mech3/app_mission.cpp`) | Its own camera refresh, through the same model and TL producers | As the producer it uses | None | As the producer it uses | The cockpit moves with the camera, so camera-only motion is wrong for it. Tag cockpit passes at the producer and give them their own transform history. Not traced further in P0 |
| HUD (`mech3/hud.cpp`, `mech3/app_hud.cpp`) | None needed | Scene-level `hud` flag | Not applicable | Not applicable | Compose after reconstruction at output resolution (P1 and P4); never an FSR input |
| Zoom window (`mech3/app_hud.cpp`, purpose `WorldZoom`) | Its own producer view with its own camera rectangle and scissor | The `WorldZoom` purpose separates it from the main view on every draw | None | As the producers it draws | A second history keyed by purpose; reset when the window opens or its size blends (#759) |

Frame boundary: `CoreState::frame` in `mech3/app_states.cpp` applies the blend
between the last two fixed steps (`interp::apply`), draws, and restores. The
blended camera inside that scope is the one to record once per drawn frame (P2,
[#107](https://github.com/roswellien/CoreCriticalProject/issues/107)).

Gaps that later phases must close before FSR can be trusted:

1. No draw carries an identity that survives to the next frame. Moving objects
   therefore have no previous pose anywhere today.
2. World-space views on TL and sky draws exist only with dynamic lighting on.
   Temporal inputs need them in every lighting mode.
3. Effects are recognisable only by blend state.
4. The cockpit needs explicit treatment.

Per the plan's gate, none of these may be papered over with zero motion vectors.

## Baseline frame times

Live `c2m1` mission with the owner's installed packs and settings, read-only:
2560x1440 render size, 2-sample SSAA, 16x anisotropic filtering, dynamic lighting
with sun shadows, hemisphere lighting on, `partial` geometry, draw distance 1200,
SDR (`hdr=0`), sound off, timed with `--frames 600 --frame-times 300`. The build
is `develop` at `0eeb5e14`, measured before this change. The change adds three
members to the renderer that only record what it already requests; the baseline
was not re-measured with them.

| GPU | Conditions | Mean | Median | p95 | p99 | Max |
| --- | --- | --- | --- | --- | --- | --- |
| RX 9070 | Card otherwise idle, driver budget 15,419 MiB (run 4) | 7.87 ms | 6.93 ms | 14.83 ms | 20.10 ms | 23.18 ms |
| RX 9070 | Same (run 5) | 7.76 ms | 6.77 ms | 14.14 ms | 20.73 ms | 22.92 ms |
| RX 9070 | A local model server also using the card; driver budget 7,499 MiB (run 1) and 11,311 MiB (run 3) | 10.38 / 10.05 ms | 8.86 / 9.05 ms | 22.22 / 17.54 ms | 24.12 / 22.03 ms | 25.64 / 23.10 ms |
| Integrated | Same settings | 85.63 ms | 85.57 ms | 88.69 ms | 95.54 ms | 102.42 ms |

- The game used 6,805 MiB of video memory in this mission (driver usage after
  mission preload). With the model server running, one RX 9070 attempt (run 2)
  failed during mission load with `image memory failed (-2)` when the driver's
  budget fell to 2,119 MiB. Compare
  future FSR measurements only against runs taken with the card free.
- The integrated GPU did not run out of memory at these settings. Its median of
  about 86 ms (under 12 fps) at 1440p is the case upscaling is meant to help.
- These are single short runs of one mission with enhanced content. They are a
  reference point for later phases, not a benchmark.

## Checks

- `mw3ccvulkan_checks` default run, `--lens-flare`, `--scene-bindings` and
  `--geometry` give the same results with this change as on `develop`: the three
  named modes pass, and the default run stops at the existing "Canvas presentation
  changed native floating-point flags" check
  ([#405](https://github.com/roswellien/CoreCriticalProject/issues/405)) on both.
- A build without `MW3_FIDELITYFX_SDK_DIR` compiles and behaves as before.

## Decision

Proceed to P1 (internal world resolution with the HUD at output resolution). The
SDK is usable on the game's device without raising any requirement for context
creation. FSR stays out of `mw3.exe` until P4, and stays experimental until the
four coverage gaps above are closed.
