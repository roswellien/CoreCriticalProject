#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "frontend/sdl/sdl_render3d.h"
#include "renderer/original_rigid_capture.hpp"
#include "renderer/preload_budget.hpp"
#include "renderer/renderer_bridge_config.hpp"
#include "renderer/texture_source.hpp"
#include "renderer/texture_staging.hpp"
#include "producer_view_test_hook.hpp"

namespace mw34::vkscene {
struct Scene;
}
namespace mw34::temporal {
class History;
}

namespace cc_mw3_re {

struct QualityStatistics {
  // mip_levels counts generated levels below each uploaded base image.
  std::uint64_t fxaa_passes{}, anisotropic_samplers{}, mip_levels{}, menu_ripple_passes{};
};
struct AssetStatistics {
  std::uint64_t prepared_batches{}, gpu_model_draws{}, cpu_clipped_triangles{};
  // Prepared replacement upload events only.
  std::uint64_t named_textures{};
  std::uint64_t geometry_uploads{};
  std::uint64_t lit_draws{}, normal_draws{};
  std::uint64_t retired_geometry_buffers{};
  std::uint64_t gpu_prepared_vertices{}, early_prepared_models{},
      prepared_cpu_fallback_batches{};
  // Decoded world-page pixels only; excludes authored catalogs and GPU copies.
  // loaded_pages is how many pages are resident now; page_loads is how many
  // page reads from disk happened, so repeated reads of one page show up.
  std::uint64_t world_normal_decoded_bytes{}, world_normal_peak_decoded_bytes{},
      world_normal_loaded_pages{}, world_normal_page_loads{};
  std::uint64_t binding_rejected_mismatch{}, native_fingerprint_evaluations{};
  // Draw-time deferred receipt checks, independent of whether sun lighting runs.
  std::uint64_t deferred_material_admissions{};
  std::uint64_t native_geometry_cache_entries{}, native_geometry_prune_passes{};
};

// Read-only authored-check observation, sampled on the producer after the
// render worker drains. Unsupported implementations must say so explicitly.
struct SceneBindingStatistics {
  bool supported{};
  std::uint64_t textures{}, commands{}, draws{}, recycled_scenes{};
  // How often an empty producer Scene took over a pooled Scene's storage. The pool
  // keeps its size when the producer Scene gives storage back in exchange, so the size
  // alone cannot show an adoption.
  std::uint64_t storage_adoptions{};
  std::size_t draw_capacity{}, order_capacity{};
};

class VulkanFrameRenderer : public sdlfe::FrameRenderer {
public:
  // Successful visible presentations, including SUBOPTIMAL, across scene
  // resets.
  virtual std::uint64_t presentation_count() const = 0;
  virtual QualityStatistics quality_statistics() const = 0;
  virtual AssetStatistics asset_statistics() const = 0;
  virtual cc::geometry::Statistics geometry_statistics() const = 0;
  virtual SceneBindingStatistics scene_binding_statistics() { return {}; }
  virtual bool observe_producer_views(testing::ProducerViewObserver*) { return false; }
  virtual mw34::temporal::History camera_history_state() = 0;
};

RendererBridgeConfig configure_bridge(
    sdlfe::RendererBackend backend = sdlfe::RendererBackend::core_critical_dxgi,
    const sdlfe::CoreCriticalQuality &quality = {},
    const sdlfe::CoreCriticalAssets &assets = {});

std::unique_ptr<VulkanFrameRenderer> make_renderer(
    SDL_Window *window,
    sdlfe::RendererBackend backend = sdlfe::RendererBackend::core_critical_dxgi,
    const sdlfe::CoreCriticalQuality &quality = {},
    const sdlfe::CoreCriticalAssets &assets = {});

struct PreparedBatchDraw;
namespace testing {
struct NamedTextureTestState {
  unsigned width{}, height{}, source_width{}, source_height{};
  std::vector<std::uint32_t> pixels;
  // The 16-bit format the frontend tagged the texels with (#518).
  mw34::texture_staging::Pack16 pack16{};
};
NamedTextureTestState named_texture_state(VulkanFrameRenderer &renderer,
                                          int32_t handle);

struct StagingTestState {
  std::size_t peak_bytes{}, early_completions{}, early_log_lines{};
  // Pending bytes/packets seen at the first local-light flush after the last mission change.
  std::size_t first_flush_pending_bytes{}, first_flush_pending_packets{};
  std::size_t recycled_scenes{}, retained_scene_bytes{};
  // Packets larger than the whole allowance that were staged alone instead of failing, and the
  // warning lines written for them (at most one per mission).
  std::size_t oversized_packets{}, oversized_log_lines{};
};
StagingTestState staging_state(VulkanFrameRenderer &renderer);
// Whether this renderer prepares scenes while the GPU draws earlier ones (#1150).
bool scene_overlap(VulkanFrameRenderer &renderer);
// What the renderer really runs with after trying the player's upscaler (#869).
struct UpscalerTestState {
  bool fsr{}, temporal_inputs{}, fxaa{};
  unsigned samples_x{}, world_scale_percent{};
  std::string fsr_version; // empty until FSR was created
  bool failed{}, reduced_world_active{};
  std::uint64_t upscaled_frames{};
};
UpscalerTestState upscaler_state(VulkanFrameRenderer &renderer);
// True when the lighting the renderer submits equals its configured stock lighting
// (no mission campaign profile applied).
bool display_lighting_is_stock(VulkanFrameRenderer &renderer);
std::optional<std::array<float, 3>> displayed_ground_albedo(VulkanFrameRenderer &renderer);
// #971, checks only: what reads a cockpit decal picture by name at full
// precision (zvid::read_full_precision_texture by default).
using DecalPictureReader =
    std::function<bool(const char *, std::int32_t *, std::int32_t *, std::vector<std::uint32_t> *)>;
void set_decal_picture_reader(VulkanFrameRenderer &renderer, DecalPictureReader reader);
// Checks only: the prepared skin cache's decoded-byte budget.
void set_skin_cache_budget(VulkanFrameRenderer &renderer, std::size_t bytes);
// #971: emit one prepared batch draw into the current scene through the GPU
// prepared path (or its cpu-reference oracle), as a cockpit draw does.
void emit_prepared_batch_for_test(VulkanFrameRenderer &renderer, const PreparedBatchDraw &draw,
                                  const ::platform::ModelDrawContext &context);
// #598: emit one or more prepared batches through emit_prepared() with one
// shared local diagnostic so checks can exercise multi-batch CPU deformation
// fallback, first-refusal-wins, and strict diagnostics directly.
void emit_prepared_for_test(VulkanFrameRenderer &renderer, const PreparedBatchDraw &draw,
                            const ::platform::ModelDrawContext &context,
                            std::size_t batch_count = 1);
// #598: exercise screen-2D buffer-full and unavailable-pipeline handling in
// partial (counted CPU fallback) and strict gpu (visible failure) modes.
struct NativeAlphaTestState {
  std::array<unsigned, 4> pipelines{};
  unsigned hypot_contract_checks{};
  bool ready{};
  unsigned scene_pipelines{};
};
NativeAlphaTestState native_alpha_state_for_test(VulkanFrameRenderer &renderer);
void warm_scene_pipelines_for_test(VulkanFrameRenderer &renderer);
void set_native_alpha_storage_limit_for_test(VulkanFrameRenderer &renderer, std::size_t bytes);
void set_native_hypot_contract_for_test(VulkanFrameRenderer &renderer, std::optional<bool> qualified);
void set_screen_2d_capacity_for_test(VulkanFrameRenderer &renderer, std::size_t max_records);
void set_screen_2d_pipeline_unavailable_for_test(VulkanFrameRenderer &renderer, bool unavailable);
// Remove RTE support or independent FP32 rounding from the queried device properties.
void set_screen_2d_rounding_unsupported_for_test(VulkanFrameRenderer &renderer, bool independence);
// Skin texture slots not yet released (queued stale slots and slots without an owner).
std::size_t pending_skin_retirements(VulkanFrameRenderer &renderer);
// The projection {near, ax, ay, cx, cy, far} of the producer scene's last GPU model draw.
std::array<float, 6> last_model_projection(VulkanFrameRenderer &renderer);

// Retained allocation terms and the checked total of one packet's byte count.
struct PacketByteBreakdown {
  std::size_t geometry{}, lit_normals{}, raw_fog{}, total{}, native_alpha{};
};
PacketByteBreakdown packet_byte_breakdown(const mw34::vkscene::Scene &scene);

// Exercise the real retained-packet rejection path without allocating a full
// production allowance. Normal frontend construction always uses the native cap.
std::unique_ptr<VulkanFrameRenderer> make_renderer_with_staging_budget(
    SDL_Window *window, sdlfe::RendererBackend backend, const sdlfe::CoreCriticalQuality &quality,
    const sdlfe::CoreCriticalAssets &assets, std::size_t local_staging_budget);

struct PreloadTestState {
  bool last_preload_stopped{};
  int32_t failed_texture_handle{-1};
  mw34::vkscene::PreloadStopInfo stop_info{};
  std::size_t preload_allocation_attempts{};
  std::size_t preload_allocation_successes{};
  std::size_t stop_log_lines{};
  std::size_t batch_submissions{};
  std::uint64_t peak_batch_bytes{};
  std::size_t pending_count{};
  std::size_t peak_pending_count{};
  std::size_t pending_texture_receipt_observations{};
  std::size_t premature_texture_receipts{};
  std::uint64_t prepared_staged_bytes{};
  std::uint64_t world_normal_staged_bytes{};
  std::uint64_t native_staged_bytes{};
  std::uint64_t tracked_device_local_bytes{};
  std::size_t live_allocation_count{};
  std::vector<std::string> ordered_prepared_assets;
  std::vector<int32_t> ordered_native_handles;
  std::vector<int32_t> completed_texture_handles;
};

void set_preload_fault_injection(
    VulkanFrameRenderer &renderer,
    const mw34::vkscene::PreloadFaultInjection &fault);
void set_preload_batch_cap(VulkanFrameRenderer &renderer, std::uint64_t bytes);
void set_preload_memory_block_cap(VulkanFrameRenderer &renderer, std::uint64_t bytes);
PreloadTestState preload_test_state(VulkanFrameRenderer &renderer);
bool has_texture_receipt(VulkanFrameRenderer &renderer, int32_t handle,
                         bool sharp = false);
bool is_texture_gpu_resident(VulkanFrameRenderer &renderer, int32_t handle,
                             bool sharp = false);
// Texture memory lines printed after mission preloads so far (#518).
std::size_t texture_memory_log_count(VulkanFrameRenderer &renderer);
// The source the renderer recorded for a texture's GPU copy (#518).
mw34::vkscene::TextureSource texture_source(VulkanFrameRenderer &renderer, int32_t handle,
                                            bool sharp = false);
// The storage format of a texture's GPU copy (#518).
mw34::texture_staging::Pack16 texture_format(VulkanFrameRenderer &renderer, int32_t handle,
                                             bool sharp = false);
bool has_partial_texture_cache_entry(VulkanFrameRenderer &renderer,
                                     int32_t handle, bool sharp = false);
bool is_model_geometry_gpu_uploaded(VulkanFrameRenderer &renderer,
                                    std::uint64_t geometry_key);
bool has_partial_model_buffer_entry(VulkanFrameRenderer &renderer,
                                    std::uint64_t geometry_key);
// #496: "video memory full" lines logged so far, and render() calls so far.
std::size_t video_memory_full_log_count(VulkanFrameRenderer &renderer);
// #521: memory tables printed this session, and heaps whose reported use fits
// their size (of how many heaps).
std::size_t memory_table_log_count(VulkanFrameRenderer &renderer);
std::size_t memory_report_heaps_within_size(VulkanFrameRenderer &renderer, std::size_t &heaps);
// #521: the session object the current backend reports into, and whether it
// has printed the renderer header block.
const void *health_session_of(VulkanFrameRenderer &renderer);
bool renderer_header_printed(VulkanFrameRenderer &renderer);
// #521 device fault report: whether this renderer's device is the one a lost
// device reports from, and whether VK_EXT_device_fault is on for it.
bool is_device_fault_owner(VulkanFrameRenderer &renderer);
bool device_fault_enabled(VulkanFrameRenderer &renderer);
bool any_device_fault_owner();
std::uint64_t scene_render_frame(VulkanFrameRenderer &renderer);
// #881: skinning palette bones the last scene render uploaded, counting the identity bone at
// index 0 (the last batch's count when the world is reconstructed).
std::size_t frame_skin_palette_bones(VulkanFrameRenderer &renderer);
void free_unused_model_buffers(VulkanFrameRenderer &renderer, std::uint64_t min_age_frames);
void free_unused_textures(VulkanFrameRenderer &renderer, std::uint64_t min_age_frames);
// True while a texture the renderer freed waits for a frame to bring its pixels.
bool texture_awaiting_pixels(VulkanFrameRenderer &renderer, int32_t handle, bool sharp = false);
std::uint64_t shared_texture_staging_size(VulkanFrameRenderer &renderer);
bool shared_texture_staging_mapped(VulkanFrameRenderer &renderer);
struct MissionTargetTestState {
  bool frontend_canvas{};
  bool has_usable_targets{};
  bool has_usable_mission_targets{};
  bool has_prepared_mission_targets{};
  unsigned raster_width{}, raster_height{};
  std::uint64_t target_generation{};
  std::uint64_t target_allocations{};
};
MissionTargetTestState mission_target_test_state(VulkanFrameRenderer &renderer);
// Checks only (#107): toggles only mission_targets_unusable_ without clearing
// resident targets or prior camera history pairs.
void set_mission_targets_unusable_for_test(VulkanFrameRenderer &renderer, bool unusable);
// Checks only (#107): calls reset_drawn_camera_history() while the backend
// pointer is temporarily null, preserving producer invalidation.
void reset_drawn_camera_history_with_null_backend_for_test(VulkanFrameRenderer &renderer);
struct CanopyGpuTestState {
  std::uint64_t compute_dispatches{};
  std::uint64_t texture_uploads{};
  std::uint32_t drop_count{};
  std::uint32_t field_width{};
  std::uint32_t field_height{};
  std::uint32_t render_width{};
  std::uint32_t render_height{};
  std::uint64_t bead_texels{};
  std::uint64_t film_texels{};
  std::uint64_t film_sum{};
  bool device_local{};
};
CanopyGpuTestState canopy_gpu_test_state(VulkanFrameRenderer &renderer);
struct TemporalInputsTestReadback {
  unsigned width{}, height{};
  bool allocated{};
  std::uint64_t allocation_count{};
  std::uint32_t depth_layout{};
  std::uint32_t motion_layout{};
  std::uint32_t validity_layout{};
  std::vector<float> depth;
  std::vector<std::array<float, 2>> motion;
  std::vector<std::uint8_t> validity;
  std::vector<std::uint8_t> reactive;
  std::vector<std::array<float, 2>> fsr_motion;
  std::vector<std::uint8_t> fsr_reactive;
  std::vector<std::uint8_t> fallback_reason;
  std::array<bool, 2> reset_required{};
};
TemporalInputsTestReadback temporal_inputs_readback(VulkanFrameRenderer &renderer);
} // namespace testing

} // namespace cc_mw3_re
