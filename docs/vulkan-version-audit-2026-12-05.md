# Which Vulkan the native runtime uses (2026-12-05)

The owner asked whether the game was using the most recent Vulkan. Vulkan has
four separate version numbers that are easy to confuse. This note records what
each one is today, checked against `origin/develop` at `9da8e82b` and on the
owner's machine.

| Layer | What it is | Version today | Up to date? |
| --- | --- | --- | --- |
| Headers | Vulkan C headers the host compiles against | 1.4.321 (`VK_HEADER_VERSION 321`) | Behind the newest (1.4.357+), but it doesn't matter |
| Requested API | `VkApplicationInfo::apiVersion` the renderer asks for | **1.1** | Deliberately old. This is the "old Vulkan" the owner noticed |
| Loader | `vulkan-1.dll` loaded at run time | 1.4.357, the system loader in `C:\Windows\System32` | Yes |
| Driver, RX 9070 | AMD ICD `amdvlk64.dll` 9.2.10.416 (Adrenalin 32.0.32029.2010, 2026-11-17) | Device API 1.4.359, driver 2.0.416 | Yes |
| Driver, integrated GPU | AMD ICD `amdvlk64.dll` 9.2.10.353 (32.0.21045.29003, 2026-11-16) | Device API 1.4.315, driver 2.0.353 | Older than the RX 9070 package |

## Evidence

- **Headers.** All local and release-candidate build caches
  (`local/native-build/CMakeCache.txt` in every `F:\Worktrees\CoreCriticalProject`
  worktree, and `local/raven-modular-20261129/rc/build`) set
  `MW3_VULKAN_HEADERS=D:/Projects/MW34Recomp/local/tools/vulkan-headers-v1.4.321/include`.
  Release staging (`tools/remaster-launcher/stage_mw3_re_runtime.py`) passes the
  same `vulkan_headers` path through. The root CI (`.github/workflows/build.yml`)
  doesn't compile the Vulkan renderer. The nested
  `runtime/mw3-re/.github/workflows/renderer-build.yml` would use vcpkg's
  `vulkan-headers` port (latest at run time), but GitHub runs only root
  workflows, so that file is inherited from upstream and inactive here.
- **Requested API.** `renderer/vk_scene.hpp` sets `app.apiVersion = VK_API_VERSION_1_1`.
  The ImGui editor overlay (`renderer/editor_overlay.inc`) sets
  `info.ApiVersion = VK_API_VERSION_1_1`. The renderer uses only Vulkan 1.0
  core plus 1.1 query functions: classic render passes (`vkCmdBeginRenderPass`),
  `vkQueueSubmit`, `vkCmdPipelineBarrier`, and `VkPhysicalDeviceFeatures` with
  just `shaderClipDistance` and `samplerAnisotropy` enabled. Extensions are
  swapchain, surface/surface-capabilities-2, get-properties-2, optional
  `VK_EXT_memory_budget` and `VK_EXT_device_fault`, plus the DXGI bridge's
  external-memory/keyed-mutex ones. It doesn't use dynamic rendering,
  synchronization2, timeline semaphores, buffer device address or the
  `VkPhysicalDeviceVulkan1xFeatures` structs.
- **Loader.** `platform/vk_loader.hpp` calls `SDL_Vulkan_LoadLibrary(nullptr)`,
  then falls back to loading `vulkan-1.dll` by name. Neither the build folder nor
  the install ships a `vulkan-1.dll` (the build folder has only the SDL3 DLLs). A
  running `mw3.exe` loaded `C:\WINDOWS\SYSTEM32\vulkan-1.dll` 1.4.357.0.
- **Driver.** The ICD manifests registered for each adapter give
  `api_version` 1.4.359 (RX 9070, `amdvlk.inf_amd64_1d6da6c2496b97d2`) and
  1.4.315 (integrated GPU, `u0206089.inf_amd64_5593d468e2fdf941`). Recent RX 9070
  runs log `vulkan_device=AMD Radeon RX 9070`, `vulkan_api_version=1.4.359`,
  `vulkan_driver_version=2.0.416`. Examples are the install session
  `sessions/bf444212.../native/mw3.log` and
  `local/lighting-playtest/profile/mw3.log`. The 1.4.315 / 2.0.353 lines the owner
  saw came from integrated-GPU fallback runs. The logged `vulkan_api_version` is
  what the device supports, not what the game requests.

## What this means

The game already runs on the newest loader and the newest RX 9070 driver. The
requested API version of 1.1 doesn't slow it down: drivers run the same code
whichever version is requested. All it does is limit which core features the
renderer may use, and the renderer uses none newer than 1.1.

- **Updating the headers** (for example to 1.4.357, matching the loader) gains
  nothing at run time and adds no feature the code uses. The risk is low but not
  zero, because new headers can deprecate or rename things. The owner approved
  the update to 1.4.357 on 2026-12-05 (issue #858). The pin is recorded in
  [dependencies.md](dependencies.md#native-vulkan-host).
- **Raising `apiVersion` to 1.3** alone also gains nothing. It is worth doing
  only together with real use of 1.2/1.3 features: dynamic rendering instead of
  render passes, synchronization2, or timeline semaphores for the render worker.
  Those could reduce CPU overhead and simplify synchronization, but that is a
  renderer refactor, not a version bump. The risk is excluding GPUs or drivers
  without Vulkan 1.3 (roughly pre-2016 hardware and outdated drivers). It would
  also need a visible failure path, in line with the rule against hidden
  fallbacks.
- **The integrated GPU's driver** (API 1.4.315) is the only part that is
  actually behind. It matters only when the game falls back to the integrated
  GPU, which happens when the RX 9070's monitor is asleep. Updating the AMD
  chipset/graphics package for the integrated GPU would bring it level.

## Ray tracing and frame generation

The owner plans to add ray tracing and frame generation later. Neither is
blocked by the headers: the ray-tracing extensions were already in 1.4.321.
Both are blocked by the renderer's Vulkan 1.1 baseline.

- **Ray tracing** (`VK_KHR_acceleration_structure` with `VK_KHR_ray_query` or
  `VK_KHR_ray_tracing_pipeline`) requires buffer device addresses and
  descriptor indexing. Those are core in Vulkan 1.2 and are enabled through
  `VkPhysicalDeviceVulkan12Features`. The device must be created with a
  `VkPhysicalDeviceFeatures2` chain instead of the plain
  `pEnabledFeatures` used today. Ray queries from the existing fragment or
  compute shaders are the smaller first step (for example shadows or ambient
  occlusion). A full ray-tracing pipeline is a much larger change.
- **Frame generation** (for example AMD FSR frame generation from the
  FidelityFX SDK) inserts generated frames between rendered ones. It needs
  motion vectors and depth from the renderer, plus its own presentation
  pacing. Its Vulkan backend relies on Vulkan 1.2+ features such as timeline
  semaphores; check the exact list against the SDK version chosen. The earlier
  [FidelityFX feasibility notes](fidelityfx-feasibility-2026-10-29.md) cover
  the upscaling side.
- **What both need first:** raise `apiVersion` to 1.2 or 1.3, create the device
  with a features chain, and say clearly in the log and menu when a GPU lacks a
  feature. Each feature should be an option that the renderer turns on only
  when supported, not a new minimum for the whole game. That groundwork is a reasonable first PR
  when either feature starts.
