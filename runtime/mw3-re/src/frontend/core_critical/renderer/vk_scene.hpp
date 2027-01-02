#include "depth_transfer.hpp"
#include "device_diagnostics.hpp"
#include "frontend/sdl/game_health.h"
#include "frontend/sdl/log.h"
#include "sky_backdrop.hpp"
// Vulkan scene renderer for the Direct3D 6 provider (adapted from
// tools/vulkan-probe/replay.cpp). The provider records a scene
// (transformed-and-lit vertices, fixed-function state, clears) and the renderer
// draws it into the guest render target: the target's 16-bit pixels and the
// guest z-buffer are uploaded, the scene is rasterized on the GPU, and both are
// read back into guest memory, where the game's own 2D code and Flip continue
// to use them. Colour uses R5G6B5 (the target's format, so blending happens at
// the target's precision) and depth D16 (the game's 16-bit z-buffer). The
// Vulkan loader is opened at run time; no validation layer is required
// (MW34_VK_VALIDATION=1 enables it when installed). The same device presents
// flipped frames: the guest front buffer (R5G6B5) is uploaded and blitted to a
// FIFO swapchain on the game's window (Flip waits for the vertical blank, as
// DDFLIP_WAIT did).
#pragma once
#include "capture_pixels.hpp"
#include "frontend/sdl/cpu_interval.h"
#include "frontend/core_critical/producer_view_test_hook.hpp"
#include "gamez/zclass/visual_distance.h"
#define VK_NO_PROTOTYPES
#include "buffer_reserve.hpp"
#include "camera_history.hpp"
#include "drawn_camera_frame.hpp"
#include "temporal_dump.hpp"
#include "temporal_inputs.hpp"
#include "temporal_model_history.hpp"
#include "temporal_mask_frag.h"
#include "temporal_model_vert.h"
#include "temporal_object_mask_frag.h"
#include "temporal_motion_comp.h"
#include "d3d_scene_frag.h"
#include "soft_scene_frag.h"
#include "d3d_scene_vert.h"
#include "screen_2d.hpp"
#include "screen_2d_vert.h"
#include "draw_emissions.hpp"
#include "effect_lighting_settings.hpp"

#include "canopy_film_comp.h"
#include "canopy_render_comp.h"
#include "canopy_sim_comp.h"
#include "effect_scene_frag.h"
#include "exact_uniform_runs.hpp"
#include "fixture_shadow.hpp"
#include "fixture_shadow_frag.h"
#include "fixture_shadow_vert.h"
#include "frontend_canvas.hpp"
#include "fsr4_device_features.hpp"
#include "fsr_upscaler.hpp"
#include "fxaa_frag.h"
#include "fxaa_vert.h"
#include "geometry/native_alpha.hpp"
#include "geometry/resource.hpp"
#include "geometry/terrain_detail.hpp"
#include "launcher_display.hpp"
#include "lens_flare.hpp"
#include "lens_flare_frag.h"
#include "lens_flare_vert.h"
#include "lens_flare_visibility_comp.h"
#include "light_cull_tiled_comp.h"
#include "menu_ripple_frag.h"
#include "model_scene_vert.h"
#include "native_alpha_comp.h"
#include "native_alpha_elements_comp.h"
#include "native_alpha_init_comp.h"
#include "native_alpha_large_comp.h"
#include "native_alpha_math_check_comp.h"
#include "native_alpha_small_comp.h"
#include "native_alpha_vert.h"
#include "native_geometry_vert.h"
#include "native_texture_identity.hpp"
#include "native_transparent_vert.h"
#include "night_visibility_frag.h"
#include "normal_storage.hpp"
#include "performance_monitor.hpp"
#include "platform/rgb565.hpp"
#include "platform/vk_loader.hpp"
#include "platform/wsi_surface.hpp"
#include "platform/wsi_win32_dxgi.hpp"
#include "preload_budget.hpp"
#include "platform/sha256.hpp"
#include "prepared_skinning.hpp"
#include "prepared_skinning_check_comp.h"
#include "recording_helper.hpp"
#include "renderer_bridge_config.hpp"
#include "resource_timing.hpp"
#include "shadow_anchor.hpp"
#include "soft_sprite_edges.hpp"
#include "status_model_fit.hpp"
#include "sun_lighting.hpp"
#include "sun_model_vert.h"
#include "sun_native_alpha_vert.h"
#include "sun_shadow_vert.h"
#include "sun_tl_vert.h"
#include "sun_world_vert.h"
#include "surface_detail.hpp"
#include "surface_materials.hpp"
#include "test_gpu_hang_comp.h"
#include "texture_memory_report.hpp"
#include "texture_source.hpp"
#include "texture_staging.hpp"
#include "tiled_light_stage.inc"
#include "vk_frame_trace.hpp"
#include "warm_pipelines.hpp"
#include "wet_light_tiles.hpp"
#include "wet_prepare_comp.h"
#include "world_binding.hpp"
#include "world_fast_binding.hpp"
#include "missile_exhaust.hpp"
#include "world_rain.hpp"
#include "world_scene_vert.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#include <vulkan/vulkan_core.h>
#if defined(_WIN32)
#include <cmath>
#include <exception>
#include <mutex>
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif
#include "frontend/sdl/editor_imgui.h"
#include "backends/imgui_impl_vulkan.h"
#include "editor_srgb_frag.h"
#endif

namespace mw34::vkscene {
using cc_mw3_re::RecordingHelper;
// Fixture-only failure injection; no launch or runtime setting writes these.
inline std::atomic<VkResult> native_alpha_pipeline_failure_for_test{VK_SUCCESS};
inline std::atomic<VkResult> native_alpha_scene_pipeline_failure_for_test{VK_SUCCESS};
inline std::atomic<bool> graphics_queue_without_compute_for_test{};
// Stands in for the device's storage image limit; 0 uses the real one.
inline std::atomic<std::uint32_t> storage_image_limit_for_test{};
// A lost GPU ends every path that would otherwise try something simpler.
struct DeviceLost : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// Checks only: makes the live FSR path fail while its input images or its full-size context are
// made, or while AMD records the upscale.
enum class FsrFailureForTest { none, inputs, context, dispatch };
inline std::atomic<FsrFailureForTest> fsr_failure_for_test{};
struct NativeAlphaRetirement {
    std::function<void()> free;
    std::shared_ptr<NativeAlphaRetirement> next;
};
struct NativeAlphaRetirementQueue {
    std::mutex mutex;
    std::shared_ptr<NativeAlphaRetirement> head;
    bool closed{};
    void enqueue(std::shared_ptr<NativeAlphaRetirement> item) noexcept {
        std::lock_guard lock(mutex);
        if (closed)
            return;
        item->next = std::move(head);
        head = std::move(item);
    }
};
// A slot keeps a generation for reuse. Deferred packets hold that generation
// too: even after its fence, a retained packet must never see overwritten data.
// Only a generation's final release enqueues serialized Vulkan reclamation.
struct NativeAlphaArena {
    VkBuffer upload{}, buffer{};
    void *mapped{};
    VkDeviceSize capacity{}, allocated_bytes{};
    VkDescriptorSet compute_set{};
    std::function<void()> release;
    ~NativeAlphaArena() {
        if (release)
            release();
    }
};
struct NativeAlphaOutput {
    NativeAlphaOutput() = default;
    NativeAlphaOutput(const NativeAlphaOutput &) = delete;
    NativeAlphaOutput &operator=(const NativeAlphaOutput &) = delete;
    VkBuffer buffer{};
    VkDeviceSize size{};
    VkDeviceSize buffer_offset{};
    VkDeviceSize input_upload_offset{};
    std::uint64_t prepare_epoch{};
    const void *prepare_owner{};
    std::shared_ptr<const NativeAlphaArena> arena;
    bool device_local{};
    // Producer-owned immutable input; Vulkan resources are made only by the
    // renderer when the containing scene is recorded.
    std::vector<std::uint32_t> input;
    VkDescriptorSet compute_set{};
    VkBuffer upload{};
    std::function<void()> release;
    void reset() noexcept {
        buffer = {};
        prepare_owner = nullptr;
        prepare_epoch = 0;
        arena.reset();
        if (release) {
            auto owned = std::move(release);
            release = {};
            owned();
        }
    }
    ~NativeAlphaOutput() { reset(); }
};
struct MenuRipplePass {
    float center_u{}, center_v{}, scale_u{}, scale_v{};
    float inner{}, outer{}, amplitude{}, wavelength{}, phase{};
    bool has_clip{};
    float clip_u0{}, clip_v0{}, clip_u1{}, clip_v1{};
};
// rgba8888: host-composed straight-alpha RGBA (GPU HUD images: RGB565 colour
// with the image's alpha mask or colour key), carried in pixels32 (R, G, B, A
// bytes in memory order).
enum class TexFormat { rgb565, argb1555, argb4444, rgba8888 };
// key identifies a guest surface; hash identifies its current content. A cached
// version may omit pixel payloads; a changed version must supply width * height
// pixels.
struct TextureRef {
  std::uint64_t key, hash;
  unsigned width, height;
  TexFormat format;
  std::vector<std::uint16_t> pixels;
  std::vector<std::uint32_t> pixels32;
  // What the texture holds (#518). Last, so references built without it stay guest surfaces.
  TextureSource source{TextureSource::guest};
  // The 16-bit format pixels32 was widened from, exactly (#518): the frontend
  // knows it from the game's upload key or its own conversion. None when the
  // texels are real 8-bit data or their origin is unknown; never guessed.
  mw34::texture_staging::Pack16 pack16{mw34::texture_staging::Pack16::none};
};
// Fixed-function state that selects a pipeline: blend enable/source/destination
// (D3DBLEND), depth enable/function (D3DCMP)/write, cull mode (D3DCULL).
// A PipelineKey source factor past D3DBLEND's range: source and destination ONE combined by
// VK_BLEND_OP_REVERSE_SUBTRACT (destination - source), for the HD menu's negative added light.
constexpr std::uint8_t kReverseSubtractBlend = 14;
struct PipelineKey {
  std::uint8_t blend, src, dst, zenable, zfunc, zwrite, cull,
      points = 0; // points: D3DPT_POINTLIST input assembly
  std::uint64_t packed() const {
    return std::uint64_t(blend) | std::uint64_t(src) << 8 |
           std::uint64_t(dst) << 16 | std::uint64_t(zenable) << 24 |
           std::uint64_t(zfunc) << 32 | std::uint64_t(zwrite) << 40 |
           std::uint64_t(cull) << 48 | std::uint64_t(points) << 56;
  }
  // The reverse of packed(); the bits above `points` are not part of this key.
  static PipelineKey unpacked(std::uint64_t bits) {
    const auto byte = [bits](unsigned shift) { return std::uint8_t(bits >> shift); };
    return {byte(0),  byte(8),  byte(16), byte(24),
            byte(32), byte(40), byte(48), std::uint8_t(byte(56) & 1)};
  }
};
// Shader ABI: these arrays and the model extension below must match the
// compiled SPIR-V layouts. Keep the size and offset assertions when editing
// either side.
struct Push {
  float target[4], fog[4], factor[4];
  std::uint32_t mode[4];
};
static_assert(sizeof(Push) == 64);
struct TlPush {
  Push base;
  std::array<float, 4> radial_projection;
  // Effect sprites (#892): x the camera's near plane in world units and y the
  // fade distance, zero unless the draw keeps kSoftEdgeFlag; z the fireball
  // brightness, read only with kFireballFlag.
  std::array<float, 4> soft_edge;
  // The wet screen pass only (#997): rows 1 and 2 of the camera with the eye's
  // y and z in w. Row 0 and the eye's x go in Push::factor.
  std::array<float, 4> wet_camera1, wet_camera2;
};
static_assert(sizeof(TlPush) == 128 && offsetof(TlPush, radial_projection) == 64 &&
              offsetof(TlPush, soft_edge) == 80 && offsetof(TlPush, wet_camera1) == 96);
using ModelVertex = cc::geometry::Vertex;
static_assert(sizeof(ModelVertex) == 32);
struct ModelGeometry {
  std::uint64_t key{}, hash{};
  std::vector<ModelVertex> vertices;
  std::vector<std::uint32_t> bone_indices;
  std::vector<std::uint32_t> indices;
  std::weak_ptr<const cc::geometry::Resource> source;
};
struct ModelInstance {
  std::shared_ptr<const mw34::skinning::Palette> skin;
  std::shared_ptr<const ModelGeometry> geometry;
  std::array<float, 12> camera{};
  std::array<float, 12> world_to_camera{};
  bool has_world_to_camera{};
  std::array<float, 6> projection{};
  std::uint32_t color{};
  float diagnostic_fog_factor{1.f};
  bool world{};
  bool gpu_vertices{}; // Projection, depth clipping and fog require no CPU TL
                       // stream.
  std::array<float, 12> sun_normal{}, sun_world{};
  bool sun_eligible{};
  std::uint64_t shadow_source{};
  std::shared_ptr<const cc::geometry::Resource> source;
  std::array<float, 4> geometry_fog0{}, geometry_fog1{};
  float geometry_near{};
  // Ours (#1199): development-only stable identity for FidelityFX P3a moving
  // GPU model motion. Null when MW34_TEMPORAL_INPUTS is off.
  std::shared_ptr<const mw34::temporal::ModelObjectKey> temporal_identity{};
};
// The inverse of the last world camera asked for. Nearly all models of a scene are drawn with
// the same camera, so one is enough.
class WorldCameraInverse {
public:
  // Throws for a camera that has no inverse, each time it is asked for.
  const mw34::tiled::Mat34 &of(const mw34::tiled::Mat34 &world_to_camera) {
    // Bytes, not values: -0 and +0 are equal but can give a different inverse. A missed
    // match only costs working the inverse out again.
    const bool is_same_camera =
        valid_ && std::memcmp(&camera_, &world_to_camera, sizeof camera_) == 0;
    if (!is_same_camera) {
      valid_ = false;
      inverse_ = mw34::tiled::inverse_affine(world_to_camera);
      camera_ = world_to_camera;
      valid_ = true;
    }
    return inverse_;
  }

private:
  mw34::tiled::Mat34 camera_{}, inverse_{};
  bool valid_ = false;
};
// The view a GPU model draw was recorded with, as the camera-to-world rows a
// TL draw carries in Tl::camera_world. Haze and sky shading take the eye
// position from that matrix's translation. ModelInstance::camera is
// model-to-camera instead: its translation is the model's origin as seen from
// the camera, so reading it as the eye pointed the haze and sun glow of a
// whole frame in a direction that changed with which draw came first.
// Returns nothing for a degenerate transform, which then gives no eye.
// `inverses` is kept by the caller for the models of one scene.
inline std::optional<std::array<float, 12>> model_camera_world(const ModelInstance &model,
                                                               WorldCameraInverse &inverses) {
  try {
    if (model.has_world_to_camera &&
        mw34::tiled::matches_model_camera(model.world_to_camera, model.sun_world, model.camera))
      return inverses.of(model.world_to_camera);
    // Camera to world = model to world after camera to model.
    return mw34::tiled::compose_affine(model.sun_world, mw34::tiled::inverse_affine(model.camera));
  } catch (const std::exception &) {
    return std::nullopt;
  }
}
// The same view as a TL draw would carry it. GPU model projections keep a
// -0.5 pixel-centre offset that TL coordinates already include, so the TL
// camera reconstruction needs the exact centre back (as prepared_draw.hpp does).
inline std::optional<mw34::sun::Tl> model_tl_view(const ModelInstance &model,
                                                  WorldCameraInverse &inverses) {
  const auto camera_world = model_camera_world(model, inverses);
  if (!camera_world)
    return std::nullopt;
  mw34::sun::Tl view;
  view.camera_world = *camera_world;
  view.projection = model.projection;
  view.projection[3] += .5f;
  view.projection[4] += .5f;
  return view;
}
struct ModelPush {
  Push base;
  std::array<float, 12> camera;
  std::array<float, 4> projection;
};
static_assert(sizeof(ModelPush) == 128 && offsetof(ModelPush, camera) == 64 &&
              offsetof(ModelPush, projection) == 112);
// Ours (#971): the producer of a draw that needs its own transform history
// later (motion vectors), and its stable identity. Data only today.
enum class DrawProducer : std::uint8_t { unspecified, cockpit };
struct DrawStableKey {
  std::uintptr_t instance{};
  std::uint64_t generation{};
  std::uint32_t batch{};
  bool valid{};
  bool operator==(const DrawStableKey &) const = default;
};
struct Draw {
    std::shared_ptr<const NativeAlphaOutput> native_alpha;
    VkDeviceSize native_alpha_vertex_offset{}, native_alpha_index_offset{};
    std::array<float, 4> native_alpha_canvas{};
    unsigned first, count;
    int texture;
    int normal_texture{-1};
    unsigned sampler;
    PipelineKey key;
    Push push;
    VkRect2D scissor;
    std::shared_ptr<const ModelInstance> model{};
    std::shared_ptr<const mw34::sun::Tl> sun_tl{};
    // Camera-space smooth normals for CPU-clipped/deformed TL geometry.
    // Owned until submission; never retained as immutable model cache entries.
    std::shared_ptr<const std::vector<std::array<float, 3>>> lit_normals{};
    // Parallel TL fog stream: xyz are unclamped factors when w == 1;
    // x is unquantised legacy visibility when w == 2. Zero w uses packed alpha.
    std::shared_ptr<const std::vector<std::array<float, 4>>> raw_fog{};
    unsigned char sky{};
    std::shared_ptr<const mw34::sun::Tl> sky_view{};
    // Reuse the retired camera-snapshot slot for dump-only attribution. Leaving
    // it null otherwise preserves Draw/Scene sizes and off-path staging boundaries.
    std::shared_ptr<mw34::temporal::TemporalDrawDiag> temporal_diag{};
    unsigned detail_role{};
    bool native_sky{};
    std::uint64_t shadow_source{};
    std::function<bool()> shadow_valid;
    bool condition_schematic{};
    bool depth_only{};
    std::uint32_t emission_index{mw34::submission::DrawEmissions::none};
    // Sun material surface parameters (roughness, reflectivity, metallic, active)
    // and eye (world xyz, valid); owned values, zero preserves the legacy path.
    std::array<float, 4> surface_parameters{};
    std::array<float, 4> surface_eye{};
    std::shared_ptr<const mw34::materials::HeightBinding> height_binding;
    bool geometry_debug_normals{};
    ::platform::ProducerView producer_view{};
    // Temporal inputs only: drawn with the main view's camera by a pass without a producer view
    // (the cockpit and the arms seen from it).
    bool main_camera_pass{};
    // #771: a prepared (replacement) mech draw. Legacy and cpu-reference geometry
    // emit these as TL draws with no model, so this flag is what tells them apart
    // from world draws when choosing the mech or the ground normal strength.
    bool prepared_model{};
    DrawProducer producer{};
    DrawStableKey stable_key{};
    // Ours (#997): the world rain's cockpit glass. The scene's colour is copied
    // just before this draw, so its shader can show the world bent through the
    // water on the glass.
    bool scene_color{};
    // Ours (#1148): bind the GPU-simulated canopy water field texture at set 0
    // binding 0 instead of a CPU-uploaded texture slot.
    bool canopy_glass{};
    // Ours (#997): the wet screen pass (d3d_scene.frag), with the main view's
    // camera (rows 0..2 of the world-to-view rotation, then the eye) and the
    // wetness, puddles and rain clock it draws with.
    bool wet_pass{};
    // Ours (#1074): what this world TL sprite contributes to the isolated wet
    // effects reflection source mask (None, Light, or Fire).
    mw34::world_rain::EffectsReflectionSource effects_reflection_source{
        mw34::world_rain::EffectsReflectionSource::None};
    // The effects reflection pass: replays eligible effects into effectsColor
    // and adds their reflections over the wet surfaces.
    bool effects_color{};
    // Ours (#107): positively identified static native terrain/scenery.
    bool static_scenery{};
    // Ours (#598): GPU-expanded screen-2D primitive batch. When screen_2d is true,
    // first/count index Scene::screen_2d_records (instances), not Scene::vertices.
    bool screen_2d{};
    cc::geometry::Screen2DKind screen_2d_kind{cc::geometry::Screen2DKind::rect};
    std::uint32_t screen_2d_vertex_count{};
    std::array<float, 4> screen_2d_clip{}, screen_2d_viewport{};
    std::array<float, 12> wet_camera{};
    std::array<float, 4> wet_state{};
};
// True when a draw's normal map uses the mech normal strength rather than the
// ground strength: prepared mech draws on any geometry path, and non-world
// GPU model draws.
inline bool uses_mech_normals(const Draw &d) {
  return d.prepared_model || (d.model && !d.model->world);
}
struct Clear {
  unsigned flags;
  float color[4];
  float z;
  std::vector<VkRect2D> rects;
};
// index addresses clears or draws according to clear. Keep this stream in guest
// submission order: grouping all clears before draws would change the frame.
struct Command {
  bool clear;
  unsigned index;
};
struct Scene {
  double detail_time{};
  mw34::detail::Settings detail_settings{};
  std::uint64_t world_frame{}, world_generation{}, world_context{};
  std::array<float, 3> world_eye{};
  bool world_eye_valid{};
  // Ours (#997): how wet the world is this scene (0 dry, or world rain off).
  float world_wetness{};
  // The rain clock in seconds, wrapped to keep float precision (the wet
  // layer's moving streams and the puddles' ripples).
  float world_rain_clock{};
  // The lightning's light: flash (0 none), azimuth and elevation in degrees.
  std::array<float, 3> lightning{};
  // Ours (#1148): immutable cockpit canopy droplet update for GPU compute.
  mw34::world_rain::CanopySceneUpdate canopy_update{};
  // Private authored-fixture capture. Mode 1 packs the actual fragment UV in
  // four raw bytes; production guest color remains the ordinary RGB565 copy.
  unsigned pom_diagnostic_mode{};
  bool pom_raw_readback{};
  std::vector<unsigned char> pom_rgba8;
  std::vector<float> pom_depth32;
  mw34::effects::Uniform effect_lights{};
  unsigned width, height;
  std::vector<std::uint16_t> color,
      depth; // in/out, tightly packed width*height
  bool has_depth;
  bool frontend_canvas{};
  bool hud{}; // Host HUD/overlay draws keep their original sampling and follow
              // world AA.
  bool guest_surface_write{}; // DirectDraw surface operation outside the 3D
                              // command stream.
  std::vector<unsigned char> vertices; // 32-byte TL vertices, triangle list
  // Ours (#598): compact 64-byte screen-2D records expanded in screen_2d.vert.
  std::vector<cc::geometry::Screen2DRecord> screen_2d_records;
  std::vector<TextureRef> textures;
  std::vector<Draw> draws;
  std::vector<std::shared_ptr<const ModelGeometry>> model_warmup;
  mw34::submission::DrawEmissions emissions;
  std::vector<Clear> clears;
  std::vector<Command> order;

  bool texture_slot_matches(std::size_t slot, std::uint64_t key,
                            std::uint64_t version, unsigned texture_width,
                            unsigned texture_height) const {
    if (slot >= textures.size())
      return false;
    const auto &texture = textures[slot];
    return texture.key == key && texture.hash == version &&
           texture.width == texture_width && texture.height == texture_height;
  }
};

// Owns the loader, device, caches, render targets and child presentation
// window. The provider must serialize access; these mutable resources have no
// internal lock. Scene and presentation submissions use separate command pools
// and fences on one queue.
class Renderer {
public:
  // Set only by the producer after draining all existing worker jobs.
  cc_mw3_re::testing::ProducerViewObserver* producer_view_observer{};
  struct WindowSurface {
    std::vector<const char *> extensions;
    std::function<VkSurfaceKHR(VkInstance)> create;
    std::function<void(VkInstance, VkSurfaceKHR)> destroy;
    std::function<bool(cc_mw3_re::platform::NativeWindowHandle)> is_visible;
    std::function<void(cc_mw3_re::platform::NativeWindowHandle, long *, long *)>
        get_drawable_size;
  };
  struct Quality {
    unsigned samples_x, samples_y, anisotropy;
    bool fxaa;
  };
  enum class ColorTarget { device_default, rgba8 };
  static constexpr unsigned scene_texture_bindings = 3;
  static std::array<unsigned, 2> material_descriptor_counts(std::uint64_t capacity) {
    if (capacity > (std::uint64_t(UINT32_MAX) - 2) / 5)
      throw std::runtime_error("Material descriptor pool arithmetic overflow");
    return {unsigned(capacity * 5 + 2), unsigned(capacity * 2 + 1)};
  }
  static unsigned material_descriptor_capacity(std::uint64_t draw_count,
                                                std::uint64_t caster_count) {
    constexpr std::uint64_t limit = (std::uint64_t(UINT32_MAX) - 2) / 5;
    if (draw_count > limit || caster_count > limit - draw_count ||
        draw_count + caster_count > limit - 64)
      throw std::runtime_error("Scene material descriptor capacity overflows Vulkan counts");
    return unsigned(draw_count + caster_count + 64);
  }
  // An explicit format preference lets format-sensitive callers exercise the
  // RGBA fallback without changing device capabilities or process settings.
  explicit Renderer(ColorTarget color_target = ColorTarget::device_default,
                    WindowSurface source = {},
                    Quality quality = {1, 1, 1, false}, bool models = false,
                    mw34::sun::Settings lighting = {},
                    bool native_geometry = false,
                    cc_mw3_re::RendererBridgeConfig config = {})
      : use_native_geometry(native_geometry),
        profile_cpu(config.cpu_profile || sdlfe::cpu_profile_requested()),
        profile_gpu(config.gpu_profile),
        require_rgba8(color_target == ColorTarget::rgba8),
        surface_source(std::move(source)), quality_settings(quality),
        use_gpu_models(models), lighting_settings(lighting),
        bridge_config(std::move(config)),
        effects_settings(mw34::effects::settings(
            bridge_config, lighting_settings.enabled)) {
    if (surface_source.create) {
      bridge_config.dxgi_present = false;
    }
    if (bool(surface_source.create) != bool(surface_source.destroy))
      throw std::runtime_error(
          "Vulkan surface creation and destruction must have one owner");
    if (surface_source.create && surface_source.extensions.empty())
      throw std::runtime_error("Vulkan surface requires instance extensions");
    if (bridge_config.temporal_jitter && !bridge_config.temporal_inputs)
      throw std::runtime_error(
          "MW34_TEMPORAL_JITTER requires MW34_TEMPORAL_INPUTS");
    if (bridge_config.fsr) {
      if (!mw34::fsr::available())
        throw mw34::fsr::Unavailable(
            "FSR needs a build configured with MW3_FIDELITYFX_SDK_DIR");
      if (!bridge_config.temporal_inputs || !bridge_config.temporal_jitter)
        throw std::runtime_error("FSR requires temporal inputs and jitter");
      // FSR is the anti-aliasing: a second filter would blur or double its work.
      if (quality.fxaa || quality.samples_x != 1 || quality.samples_y != 1)
        throw std::runtime_error("FSR requires anti-aliasing off");
    }
    if (!bridge_config.temporal_dump_frames.empty() && !bridge_config.temporal_inputs)
      throw std::runtime_error(
          "MW34_TEMPORAL_DUMP requires MW34_TEMPORAL_INPUTS");
    if ((quality.samples_x != 1 && quality.samples_x != 2) ||
        (quality.samples_y != 1 && quality.samples_y != 2) ||
        (quality.samples_x == 1 && quality.samples_y != 1) ||
        (quality.fxaa && (quality.samples_x != 1 || quality.samples_y != 1)) ||
        (quality.anisotropy != 1 && quality.anisotropy != 2 &&
         quality.anisotropy != 4 && quality.anisotropy != 8 &&
         quality.anisotropy != 16))
      throw std::runtime_error("Invalid Vulkan quality configuration");
  }
  bool alpha_target() const { return rgba; }
  struct ResidentPresentResult {
    VkResult acquire = VK_NOT_READY;
    VkResult present = VK_NOT_READY;
    double completion{};
    // Borrowed until the worker starts its next renderer operation.
    std::span<const uint8_t> pixels;
    bool rgba_pixels{};
  };
  struct VideoMemoryPressure {
    uint64_t recoveries{}, model_omissions{}, texture_substitutions{}, preload_stops{};
  };
  VideoMemoryPressure memory_pressure;
  std::string device_name;
  uint32_t driver_version{};
  uint64_t swapchain_generation{};
  VkPresentModeKHR swapchain_mode = VK_PRESENT_MODE_MAX_ENUM_KHR;
  bool immediate_swapchain() const {
    return swapchain && swapchain_mode == VK_PRESENT_MODE_IMMEDIATE_KHR;
  }
  mw34::temporal::History camera_history;
  mw34::temporal::ModelHistory model_history;
  bool temporal_world_written_{};
  void discard_drawn_camera_frame() {
    camera_history.discard();
    model_history.clear();
    reset_temporal_jitter();
    temporal_world_open_ = false;
    temporal_frame_poisoned_ = false;
    temporal_world_written_ = false;
    temporal_depth_captured_this_frame_ = false;
    temporal_mask_initialized_this_frame_ = false;
    reset_temporal_object_registry();
    reset_temporal_frame_diagnostics();
  }
  auto temporal_inputs_readback_for_test() { return readback_temporal_inputs(true); }
  std::vector<std::uint8_t> output_color_for_test() { return read_output_color(); }
  // Frames upscaled, history resets, frames shown without FSR.
  std::array<std::uint64_t, 3> fsr_totals_for_test() const {
    return {fsr_dispatches_, fsr_resets_, fsr_skipped_frames_};
  }
  // True once FSR failed after the start. The owner builds its next renderer without FSR. Safe
  // to read while another thread renders.
  bool upscaler_failed() const noexcept { return fsr_failed_.load(); }
  Quality quality_for_test() const { return quality_settings; }
  const cc_mw3_re::RendererBridgeConfig &bridge_config_for_test() const { return bridge_config; }
  std::string fsr_version_for_test() const { return fsr_ ? fsr_->version() : std::string{}; }
  void (*temporal_dispatch_probe_for_test)(){};
#ifndef MW3_PACKAGE_BUILD
  struct CommandDispatchTableForTest {
    PFN_vkBeginCommandBuffer *begin_command_buffer{};
    PFN_vkEndCommandBuffer *end_command_buffer{};
    PFN_vkCmdBeginRenderPass *cmd_begin_render_pass{};
    PFN_vkCmdEndRenderPass *cmd_end_render_pass{};
    PFN_vkCmdSetViewport *cmd_set_viewport{};
    PFN_vkCmdSetScissor *cmd_set_scissor{};
    PFN_vkCmdBindPipeline *cmd_bind_pipeline{};
    PFN_vkCmdClearAttachments *cmd_clear_attachments{};
    PFN_vkCmdDraw *cmd_draw{};
    PFN_vkCmdDispatch *cmd_dispatch{};
    PFN_vkCmdPipelineBarrier *cmd_pipeline_barrier{};
    PFN_vkCmdCopyImageToBuffer *cmd_copy_image_to_buffer{};
    PFN_vkCmdCopyBufferToImage *cmd_copy_buffer_to_image{};
    PFN_vkCmdClearColorImage *cmd_clear_color_image{};
    PFN_vkQueueSubmit *queue_submit{};
  };
  CommandDispatchTableForTest command_dispatch_for_test() noexcept {
    return {
        &f.vkBeginCommandBuffer,     &f.vkEndCommandBuffer,
        &f.vkCmdBeginRenderPass,     &f.vkCmdEndRenderPass,
        &f.vkCmdSetViewport,         &f.vkCmdSetScissor,
        &f.vkCmdBindPipeline,        &f.vkCmdClearAttachments,
        &f.vkCmdDraw,                &f.vkCmdDispatch,
        &f.vkCmdPipelineBarrier,     &f.vkCmdCopyImageToBuffer,
        &f.vkCmdCopyBufferToImage,   &f.vkCmdClearColorImage,
        &f.vkQueueSubmit,
    };
  }
#endif
  void invalidate_camera_history(mw34::temporal::Reset reason) {
    if (bridge_config.temporal_inputs) {
      camera_history.invalidate(reason);
      model_history.clear();
      reset_temporal_object_registry();
      reset_temporal_jitter();
      if (reason == mw34::temporal::Reset::transition) {
        temporal_frame_poisoned_ = false;
        temporal_world_written_ = false;
        temporal_depth_captured_this_frame_ = false;
        temporal_mask_initialized_this_frame_ = false;
        reset_temporal_frame_diagnostics();
      }
    }
  }
  void complete_camera_history(std::uint64_t frame, std::uintptr_t target,
                               const char *admission = "none") {
    if (!bridge_config.temporal_inputs)
      return;
    camera_history.complete(frame, target);
    log_camera_history(frame, admission);
  }
  void log_camera_history(std::uint64_t frame, const char *admission) {
    unsigned valid = 0, mode_mask = 0;
    for (const auto &[view, pair] : camera_history.pairs()) {
      valid += pair.valid();
      if (pair.current) {
        const unsigned camera_mode = pair.current->mode & 0xffffU;
        if (camera_mode < 32)
          mode_mask |= 1U << camera_mode;
      }
    }
    MW3_LOG(I,
                 "Camera history frame=%llu views=%zu pairs=%u mode_mask=%x "
                 "reset=%s rejected=%s mismatch=%s\n",
                 (unsigned long long)frame, camera_history.pairs().size(),
                 valid, mode_mask,
                 mw34::temporal::name(camera_history.last_reset()), admission,
                 camera_history.disagreement());
    // The line above is repeat-limited, so a reset or a zoom view appearing
    // mid-mission may not show. Report every change of state, unthrottled, so
    // a live run shows where history broke and where it recovered.
    const CameraHistoryLogState state{camera_history.pairs().size(), valid,
                                      camera_history.last_reset()};
    if (state != last_camera_history_log_) {
      ::sdlfe::log::line(::sdlfe::log::Level::info,
                         "Camera history change frame=%llu views=%zu pairs=%u reset=%s\n",
                         (unsigned long long)frame, state.views, state.valid_pairs,
                         mw34::temporal::name(state.reset));
      last_camera_history_log_ = state;
    }
  }
  struct CameraHistoryLogState {
    std::size_t views{};
    unsigned valid_pairs{};
    mw34::temporal::Reset reset{mw34::temporal::Reset::first};
    bool operator==(const CameraHistoryLogState &) const = default;
  };
  CameraHistoryLogState last_camera_history_log_{};
  struct TemporalJitterLogState {
    bool observed{false};
    bool enabled{false};
    std::uint32_t phase_count{0};
    bool operator==(const TemporalJitterLogState &) const = default;
  };
  TemporalJitterLogState last_temporal_jitter_log_{};
  void log_temporal_jitter_state(std::uint64_t frame) {
    const bool jitter_on = bridge_config.temporal_jitter;
    std::uint32_t phase_count = 0;
    if (jitter_on) {
      const auto internal = internal_world_extent();
      const auto output = output_world_extent();
      phase_count = mw34::temporal::jitter_phase_count(internal.width, output.width);
    }
    const TemporalJitterLogState state{true, jitter_on, phase_count};
    if (state != last_temporal_jitter_log_) {
      ::sdlfe::log::line(
          ::sdlfe::log::Level::info,
          "Temporal jitter state frame=%llu enabled=%s phase_count=%u\n",
          (unsigned long long)frame, jitter_on ? "on" : "off", phase_count);
      last_temporal_jitter_log_ = state;
    }
  }
  // Output colour and depth images. World rendering can still own the swapped reduced
  // attachments; history describes the output identity regardless of that phase.
  std::array<std::uintptr_t, 2> drawn_output_identity() const {
    return {(std::uintptr_t)(reduced_world_active ? worldColor.image : colorImage.image),
            (std::uintptr_t)(reduced_world_active ? worldDepth.image : depthImage.image)};
  }
  void observe_drawn_camera_frame(const mw34::temporal::DrawnFrame::Packet& packet) {
    const auto [target, attachment] = drawn_output_identity();
    // Output pixels are the resolved extent, without SSAA samples.
    const auto output = output_world_extent();
    const auto internal = internal_world_extent();
    mw34::temporal::observe_packet(
        camera_history, packet, target, attachment,
        {width, height, output.width, output.height, internal.width, internal.height},
        current_applied_temporal_jitter());
  }
  void complete_drawn_camera_frame(const mw34::temporal::DrawnFrame::Packet& packet) {
    if (!bridge_config.temporal_inputs) return;
    // Dispatch and diagnostic IO can fail after pair construction. Keep the
    // drawn-frame clock transactional with the producer, which commits on return.
    auto saved_history = camera_history;
    const auto saved_log = last_camera_history_log_;
    const auto saved_jitter_log = last_temporal_jitter_log_;
    try {
      if (temporal_frame_poisoned_) {
        invalidate_camera_history(mw34::temporal::Reset::external_write);
      }
      observe_drawn_camera_frame(packet);
      // One completion after the whole blended draw, independent of scene,
      // packet and local-light batching. No native memory is read here.
      camera_history.complete(packet.frame, drawn_output_identity()[0]);
      if (temporal_dispatch_probe_for_test) temporal_dispatch_probe_for_test();
      // FSR resolved the same motion before the HUD. Repeat it only when something later in the
      // frame changed the camera's history, and then do not build on what FSR accumulated.
      const bool resolved_before_hud = temporal_motion_frame_ == packet.frame &&
                                       temporal_motion_reset_ == camera_history.last_reset() &&
                                       !temporal_frame_poisoned_;
      if (!resolved_before_hud) {
        fsr_last_frame_ = 0;
        dispatch_temporal_motion();
      }
      dump_temporal_frame_if_requested(packet.frame);
      log_camera_history(packet.frame, "drawn-frame");
      log_temporal_jitter_state(packet.frame);
    } catch (...) {
      camera_history = std::move(saved_history);
      last_camera_history_log_ = saved_log;
      last_temporal_jitter_log_ = saved_jitter_log;
      throw;
    }
    advance_temporal_jitter_after_frame();
    {
      std::array<bool, 2> view_has_current{false, false};
      if (temporal_depth_captured_this_frame_ && !temporal_frame_poisoned_) {
        for (const auto &[view, pair] : camera_history.pairs()) {
          if (view.role < 2u && pair.current && pair.current->frame == packet.frame)
            view_has_current[view.role] = true;
        }
      }
      model_history.commit(packet.frame, view_has_current);
    }
    temporal_world_open_ = false;
    temporal_frame_poisoned_ = false;
    temporal_world_written_ = false;
    temporal_depth_captured_this_frame_ = false;
    temporal_mask_initialized_this_frame_ = false;
    reset_temporal_object_registry();
    reset_temporal_frame_diagnostics();
  }
  std::uint64_t scenes{}, draws{}, uploads{}, submitted_draws{},
      combined_draws{};
  ~Renderer() { shutdown(); }
  // Presents a 16-bit RGB565 frame (rows of `pitch` bytes) to the window. False
  // when this device cannot present to the window (no surface/swapchain
  // support); the caller then uses its other presenter.
  bool present(cc_mw3_re::platform::NativeWindowHandle hwnd,
               const std::uint8_t *pixels, unsigned w, unsigned h,
               unsigned pitch, bool wide_world = false, bool rgba32 = false
#if defined(_WIN32)
               , sdlfe::EditorUi *editor = nullptr
#endif
               ) {
    mw34::timing::PresentBoundaryScope<mw34::timing::GpuResourceTiming>
        gpu_timing_scope(gpu_resource_timing_);
#if defined(_WIN32)
    const bool requested_editor = editor_requested(editor);
    try {
#endif
    const bool visible = surface_source.is_visible
                             ? surface_source.is_visible(hwnd)
                             : cc_mw3_re::platform::is_window_visible(hwnd);
    if (!visible)
      return true; // hidden: nothing to present
    // SDL owns the native WSI surface. The legacy presenter uses a disabled,
    // hit-test-transparent child covering the game window's client area.
    if (hwnd != presentParent) {
      if (device) {
        dropSwapchain();
        dropSurface();
      }
      if (child)
        cc_mw3_re::platform::destroy_present_child(child);
      child = surface_source.create
                  ? nullptr
                  : cc_mw3_re::platform::make_present_child(hwnd);
      presentParent = hwnd;
      if (!child && bridge_config.dxgi_present)
        throw std::runtime_error(
            "Cannot create the required DXGI presentation window");
      if (!child && !surface_source.create) {
#if defined(_WIN32)
        if (requested_editor)
          editor_check(VK_ERROR_INITIALIZATION_FAILED, "required editor presentation child unavailable");
#endif
        return false;
      }
      // A presenting instance selects the device that can present to this
      // window (on hybrid systems the display may belong to another adapter
      // than the one rendering scenes).
      if (!device)
        init(surface_source.create ? hwnd : child);
      else if (presentable && !surface(surface_source.create ? hwnd : child)) {
#if defined(_WIN32)
        if (requested_editor)
          editor_check(VK_ERROR_INITIALIZATION_FAILED, "required editor window surface unavailable");
#endif
        return false;
      }
    }
    if (!presentable || (!windowSurface && !dxgi.active())) {
#if defined(_WIN32)
      if (requested_editor)
        editor_check(VK_ERROR_INITIALIZATION_FAILED, "required editor device cannot present to this window");
#endif
      return false;
    }
    // The previous Flip's copy/blit is waited for here, before its upload
    // buffer, command pool or source image are reused, instead of right after
    // vkQueuePresentKHR (presentation stays one frame per Flip).
    if (presentInFlight) {
#if defined(_WIN32)
      if (editor_.pending) {
        std::uint32_t wait_flags = 0u;
        const std::uint64_t wait_begin = vk_trace_.sample_host_now(wait_flags);
        try {
          editor_wait_present();
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, true);
        } catch (...) {
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, false);
          throw;
        }
      } else
#endif
      {
        check(vk_trace_.wait_fence(
                  trace::Stream::Present, trace::WaitKind::PresentFence, [&] {
                    return f.vkWaitForFences(device, 1, &presentFence, VK_TRUE,
                                             10000000000ULL);
                  }),
              "wait present");
        vk_trace_.collect_completed(trace::Stream::Present);
      }
      presentInFlight = false;
    }
    if (child) {
      cc_mw3_re::platform::sync_present_child_size(hwnd, child);
    }
    if (!swapchainReady())
      return true; // minimized: nothing to present
    if (w != srcWidth || h != srcHeight || rgba32 != srcRgba)
      presentSource(w, h, rgba32);
    const unsigned bpp = rgba32 ? 4 : 2;
    ensure(presentUpload, VkDeviceSize(w) * h * bpp,
           VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    auto *dst = static_cast<std::uint8_t *>(presentUpload.mapped);
    for (unsigned y = 0; y < h; ++y)
      std::memcpy(dst + size_t(y) * w * bpp, pixels + size_t(y) * pitch,
                  size_t(w) * bpp);
    unsigned index = 0;
    VkResult r = VK_SUCCESS;
    if (!dxgi.active()) {
      r = vk_trace_.acquire_next_image(
          trace::PresentPath::UploadWsi, 0u, &index, [&] {
            return f.vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                           acquired, VK_NULL_HANDLE, &index);
          });
      if ((r == VK_ERROR_OUT_OF_DATE_KHR ||
           r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)) {
        dropSwapchain();
        if (!swapchainReady())
          return true;
        r = vk_trace_.acquire_next_image(
            trace::PresentPath::UploadWsi, 1u, &index, [&] {
              return f.vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                             acquired, VK_NULL_HANDLE, &index);
            });
      }
      if (r == VK_ERROR_OUT_OF_DATE_KHR ||
          r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) {
        dropSwapchain();
        return true;
      }
      if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        check(r, "acquire swapchain image");
    }
    const bool suboptimal_acquire = r == VK_SUBOPTIMAL_KHR;
#if defined(_WIN32)
    const bool editor_frame = prepare_editor(editor, requested_editor);
#else
    const bool editor_frame = false;
#endif
    const VkImage swap_target =
        dxgi.active() ? dxgi.image() : swapImages[index];
    VkImage game_target = swap_target;
#if defined(_WIN32)
    if (editor_frame)
      game_target = editor_.composition.color.image;
#endif
    trace::VkFrameTrace::ScopedRecord present_trace(
        vk_trace_, trace::Stream::Present, trace::SubmissionKind::PresentUpload);
    check(f.vkResetCommandPool(device, presentPool, 0), "reset present pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(presentCmd, &bi), "begin present");
    present_trace.on_cmd_began(presentCmd);
    auto bar = [&](VkImage img, VkImageLayout from, VkImageLayout to,
                   VkAccessFlags sa, VkAccessFlags da) {
      VkImageMemoryBarrier b{};
      b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      b.srcAccessMask = sa;
      b.dstAccessMask = da;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = img;
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      f.vkCmdPipelineBarrier(presentCmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
    };
    bar(srcImage.image, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {w, h, 1};
    f.vkCmdCopyBufferToImage(presentCmd, presentUpload.buffer, srcImage.image,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    bar(srcImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    if (dxgi.active())
      dxgi.acquire_image(presentCmd, f.vkCmdPipelineBarrier,
                         f.vkCmdClearColorImage);
    else
      bar(swap_target, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
          VK_ACCESS_TRANSFER_WRITE_BIT);
#if defined(_WIN32)
    if (editor_frame)
      editor_begin_composition();
#endif
    // Scaled to the window's client area with nearest sampling (the GDI
    // presenter's COLORONCOLOR).
    VkImageBlit blit{};
    blit.srcSubresource =
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int(w), int(h), 1};
    // Original menu/movie rasters retain their proportions in the centre.
    // A world readback must use the resident output's aspect ratio, rather
    // than stretching to the window on frames that need a guest upload.
    const auto destination = mw34::display::upload_presentation_rect(
        w, h, remaster_width(), remaster_height(), swapExtent.width,
        swapExtent.height, wide_world);
    blit.dstOffsets[0] = {destination.left, destination.top, 0};
    blit.dstOffsets[1] = {destination.right, destination.bottom, 1};
    if (!editor_frame && (destination.left || destination.top ||
        destination.right != int32_t(swapExtent.width) ||
        destination.bottom != int32_t(swapExtent.height))) {
      const VkClearColorValue black{};
      const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      f.vkCmdClearColorImage(presentCmd, game_target,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1,
                             &all);
      bar(game_target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    if (dxgi.active() && wide_world && remaster_width()) {
      const auto fit =
          mw34::frontend::CanvasFit::fit(remaster_width(), remaster_height(),
                                         swapExtent.width, swapExtent.height);
      blit.dstOffsets[0] = {fit.x, fit.y, 0};
      blit.dstOffsets[1] = {fit.x + fit.width, fit.y + fit.height, 1};
    }
    f.vkCmdBlitImage(presentCmd, srcImage.image,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, game_target,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                     VK_FILTER_NEAREST);
#if defined(_WIN32)
    if (editor_frame)
      editor_finish_composition(swap_target);
#endif
    draw_performance_monitor(swap_target);
    if (dxgi.active())
      dxgi.release_image(presentCmd, f.vkCmdPipelineBarrier);
    else
      bar(swap_target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0);
    present_trace.on_before_cmd_end(presentCmd);
    const VkResult present_end_r = f.vkEndCommandBuffer(presentCmd);
    present_trace.on_cmd_ended(present_end_r);
    check(present_end_r, "end present");
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    const auto shared_sync = dxgi.synchronization();
    si.pNext = dxgi.active() ? &shared_sync : nullptr;
    si.waitSemaphoreCount = dxgi.active() ? 0 : 1;
    si.pWaitSemaphores = &acquired;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &presentCmd;
    si.signalSemaphoreCount = dxgi.active() ? 0 : 1;
    si.pSignalSemaphores = dxgi.active() ? nullptr : &swapRendered[index];
    check(f.vkResetFences(device, 1, &presentFence), "reset present fence");
#if defined(_WIN32)
    if (editor_frame) {
      try {
        editor_submit(si);
        present_trace.on_external_submit_result(VK_SUCCESS, true);
      } catch (...) {
        present_trace.on_external_submit_result(VK_ERROR_UNKNOWN, true);
        throw;
      }
    } else
#endif
    check(present_trace.submit([&] {
            return f.vkQueueSubmit(queue, 1, &si, presentFence);
          }),
          "submit present");
    if (dxgi.active()) {
      presentInFlight = true;
      if (vk_trace_.dxgi_present(trace::PresentPath::UploadDxgi,
                                 present_trace.submission_id(), [&] {
                                   return dxgi.present(bridge_config.vsync);
                                 })) {
        ++presents;
        count_reduced_world_frame();
      } else {
        frame_has_reduced_world = false;
      }
      return true;
    }
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &swapRendered[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    r = vk_trace_.queue_present(
        trace::PresentPath::UploadWsi, present_trace.submission_id(), index,
        [&] { return f.vkQueuePresentKHR(queue, &pi); });
    // SUBOPTIMAL still queues a successful presentation and must signal
    // readiness.
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
      ++presents;
      count_reduced_world_frame();
    } else {
      frame_has_reduced_world = false;
    }
    if ((r == VK_ERROR_OUT_OF_DATE_KHR ||
         r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) ||
        r == VK_SUBOPTIMAL_KHR || suboptimal_acquire) {
      if (r != VK_SUBOPTIMAL_KHR && r != VK_ERROR_OUT_OF_DATE_KHR &&
          r != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
        check(r, "present");
#if defined(_WIN32)
      if (editor_.pending) {
        std::uint32_t wait_flags = 0u;
        const std::uint64_t wait_begin = vk_trace_.sample_host_now(wait_flags);
        try {
          editor_wait_present();
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, true);
        } catch (...) {
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, false);
          throw;
        }
      } else
#endif
      {
        check(vk_trace_.wait_fence(
                  trace::Stream::Present, trace::WaitKind::PresentFenceSuboptimal,
                  [&] {
                    return f.vkWaitForFences(device, 1, &presentFence, VK_TRUE,
                                             10000000000ULL);
                  }),
              "wait present");
        vk_trace_.collect_completed(trace::Stream::Present);
      }
      dropSwapchain();
      return true;
    }
    check(r, "present");
    presentInFlight = true;
    return true;
#if defined(_WIN32)
    } catch (...) {
      const auto failure = std::current_exception();
      if (requested_editor || editor_.cpu) {
        editor_note_failure(failure);
        editor_rethrow(failure);
      }
      throw;
    }
#endif
  }
  // Presents the resident scene target (lazy residency on this device: the 3D
  // scenes and the GPU HUD of the frame) directly: no guest copy, no upload.
  // False when this device cannot present to the window yet (the caller then
  // synchronizes guest memory and uses present()). The target returns to
  // attachment layout for the next scene. Present the existing GPU target
  // without a guest upload. The caller completes any pending world-quality work
  // first; queue order sequences the image accesses. false asks the provider to
  // use its upload presentation path; true also covers hidden/minimized
  // windows, where no image needs to be presented. Call on the window owner,
  // with submissions drained, before asynchronous presentation. SetWindowPos
  // can synchronously message the owning thread.
  void resize_present_window(cc_mw3_re::platform::NativeWindowHandle hwnd) {
    if (child) {
      cc_mw3_re::platform::sync_present_child_size(hwnd, child);
    }
  }
  // The window was hidden or minimized since the last present (#1262).
  void performance_monitor_interrupted() { performance_monitor_.interrupted(); }

  // Ours (#1262): copies the performance monitor's panel onto the finished output
  // image, so it is over menus and missions alike and never in a screenshot,
  // which reads the resident target. The image must be in TRANSFER_DST layout.
  // The caller has waited for the previous present, so the buffer is free.
  void draw_performance_monitor(VkImage output) {
    if (!bridge_config.performance_monitor)
      return;
    const VkFormat format = dxgi.active() ? VK_FORMAT_B8G8R8A8_UNORM : swapFormat;
    // A raw copy needs the panel's own layout: one byte per channel.
    if (format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_B8G8R8A8_SRGB &&
        format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB) {
      if (!std::exchange(performance_monitor_refused_, true))
        MW3_LOG(W, "Performance monitor: this display's format %d is not supported\n", int(format));
      return;
    }
    const double now = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const bool repainted = performance_monitor_.frame(now, swapExtent.width, swapExtent.height);
    const auto &panel = performance_monitor_.panel();
    if (panel.pixels.empty())
      return;
    if (repainted) {
      const VkDeviceSize bytes = panel.pixels.size() * sizeof(panel.pixels[0]);
      ensure(performanceUpload, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
      std::memcpy(performanceUpload.mapped, panel.pixels.data(), std::size_t(bytes));
    }
    // The panel must land after the picture that was just copied here.
    VkImageMemoryBarrier after_picture{};
    after_picture.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    after_picture.srcAccessMask = after_picture.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    after_picture.oldLayout = after_picture.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    after_picture.srcQueueFamilyIndex = after_picture.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    after_picture.image = output;
    after_picture.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    f.vkCmdPipelineBarrier(presentCmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                           &after_picture);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {int32_t(panel.x), int32_t(panel.y), 0};
    copy.imageExtent = {panel.width, panel.height, 1};
    f.vkCmdCopyBufferToImage(presentCmd, performanceUpload.buffer, output,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  }
  bool present_resident(cc_mw3_re::platform::NativeWindowHandle hwnd,
                        unsigned w, unsigned h, bool manage_window = true
#if defined(_WIN32)
                        , sdlfe::EditorUi *editor = nullptr
#endif
                        , ResidentPresentResult *result = nullptr) {
    const bool read_strict_pixels = result && bridge_config.strict_swapchain_readback;
    mw34::timing::PresentBoundaryScope<mw34::timing::GpuResourceTiming>
        gpu_timing_scope(gpu_resource_timing_);
#if defined(_WIN32)
    const bool requested_editor = editor_requested(editor);
    try {
#endif
    finish_world();
    const bool visible = surface_source.is_visible
                             ? surface_source.is_visible(hwnd)
                             : cc_mw3_re::platform::is_window_visible(hwnd);
    if (!visible)
      return true;
    if (hwnd != presentParent || (!child && !surface_source.create) ||
        !presentable || (!windowSurface && !dxgi.active()) ||
        !colorImage.image || w != width || h != height)
      return false;
    if (presentInFlight) {
#if defined(_WIN32)
      if (editor_.pending) {
        std::uint32_t wait_flags = 0u;
        const std::uint64_t wait_begin = vk_trace_.sample_host_now(wait_flags);
        try {
          editor_wait_present();
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, true);
        } catch (...) {
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, false);
          throw;
        }
      } else
#endif
      {
        check(vk_trace_.wait_fence(
                  trace::Stream::Present, trace::WaitKind::PresentFence, [&] {
                    return f.vkWaitForFences(device, 1, &presentFence, VK_TRUE,
                                             10000000000ULL);
                  }),
              "wait present");
        vk_trace_.collect_completed(trace::Stream::Present);
      }
      presentInFlight = false;
    }
    if (manage_window)
      resize_present_window(hwnd);
    if (!swapchainReady())
      return true;
    if (read_strict_pixels && (swapExtent.width != w || swapExtent.height != h))
      throw std::runtime_error("strict Vulkan swapchain extent differs from benchmark size");
    const size_t pixel_bytes = size_t(swapExtent.width) * swapExtent.height * 4;
    if (read_strict_pixels)
      ensure(readback, pixel_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    unsigned index = 0;
    VkResult r = VK_SUCCESS;
    if (!dxgi.active()) {
      const uint64_t acquire_timeout_ns = read_strict_pixels ? 5000000000ULL : UINT64_MAX;
      r = vk_trace_.acquire_next_image(
          trace::PresentPath::ResidentWsi, 0u, &index, [&] {
            return f.vkAcquireNextImageKHR(device, swapchain, acquire_timeout_ns,
                                           acquired, VK_NULL_HANDLE, &index);
          });
      if (result) result->acquire = r;
      if (read_strict_pixels && r != VK_SUCCESS)
        return false;
      if ((r == VK_ERROR_OUT_OF_DATE_KHR ||
           r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)) {
        dropSwapchain();
        if (!swapchainReady())
          return true;
        r = vk_trace_.acquire_next_image(
            trace::PresentPath::ResidentWsi, 1u, &index, [&] {
              return f.vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                             acquired, VK_NULL_HANDLE, &index);
            });
      }
      if (r == VK_ERROR_OUT_OF_DATE_KHR ||
          r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) {
        dropSwapchain();
        return true;
      }
      if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        check(r, "acquire swapchain image");
    }
    const bool suboptimal_acquire = r == VK_SUBOPTIMAL_KHR;
#if defined(_WIN32)
    const bool editor_frame = prepare_editor(editor, requested_editor);
#else
    const bool editor_frame = false;
#endif
    const VkImage swap_target =
        dxgi.active() ? dxgi.image() : swapImages[index];
    VkImage game_target = swap_target;
#if defined(_WIN32)
    if (editor_frame)
      game_target = editor_.composition.color.image;
#endif
    trace::VkFrameTrace::ScopedRecord present_trace(
        vk_trace_, trace::Stream::Present, trace::SubmissionKind::PresentResident);
    check(f.vkResetCommandPool(device, presentPool, 0), "reset present pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(presentCmd, &bi), "begin resident present");
    present_trace.on_cmd_began(presentCmd);
    auto bar = [&](VkImage img, VkImageLayout from, VkImageLayout to,
                   VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss,
                   VkPipelineStageFlags ds,
                   VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
      VkImageMemoryBarrier b{};
      b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      b.srcAccessMask = sa;
      b.dstAccessMask = da;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = img;
      b.subresourceRange = {aspect, 0, 1, 0, 1};
      f.vkCmdPipelineBarrier(presentCmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1,
                             &b);
    };
    if (in_attachment_layout || output_images_undefined)
      bar(colorImage.image,
          output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                  : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          output_images_undefined ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT,
          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT);
    if (dxgi.active())
      dxgi.acquire_image(presentCmd, f.vkCmdPipelineBarrier,
                         f.vkCmdClearColorImage);
    else
      bar(swap_target, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
#if defined(_WIN32)
    if (editor_frame)
      editor_begin_composition();
#endif
    // The frame keeps its aspect ratio (side or top bars are cleared to black
    // when the window's differs).
    const auto ss = sample_grid();
    const double ow = double(rw) / ss.x, oh = double(rh) / ss.y;
    const auto destination = mw34::display::presentation_rect(
        ow, oh, swapExtent.width, swapExtent.height);
    const int dw = destination.right - destination.left;
    const int dh = destination.bottom - destination.top;
    if (!editor_frame && (destination.left || destination.top ||
        destination.right != int32_t(swapExtent.width) ||
        destination.bottom != int32_t(swapExtent.height))) {
      const VkClearColorValue black{};
      const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      f.vkCmdClearColorImage(presentCmd, game_target,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1,
                             &all);
      bar(game_target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT);
    }
    VkImageBlit blit{};
    blit.srcSubresource =
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int(rw), int(rh), 1};
    blit.dstOffsets[0] = {destination.left, destination.top, 0};
    blit.dstOffsets[1] = {destination.right, destination.bottom, 1};
    f.vkCmdBlitImage(presentCmd, colorImage.image,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, game_target,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                     (dw == int(rw) && dh == int(rh)) ? VK_FILTER_NEAREST
                                                      : VK_FILTER_LINEAR);
#if defined(_WIN32)
    if (editor_frame)
      editor_finish_composition(swap_target);
#endif
    draw_performance_monitor(swap_target);
    if (dxgi.active())
      dxgi.release_image(presentCmd, f.vkCmdPipelineBarrier);
    else if (read_strict_pixels) {
      bar(swap_target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT);
      VkBufferImageCopy copy{};
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      copy.imageExtent = {swapExtent.width, swapExtent.height, 1};
      f.vkCmdCopyImageToBuffer(presentCmd, swap_target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               readback.buffer, 1, &copy);
      VkMemoryBarrier host_read{};
      host_read.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      host_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      host_read.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      f.vkCmdPipelineBarrier(presentCmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host_read, 0, nullptr, 0, nullptr);
      bar(swap_target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
          VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    } else
      bar(swap_target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    bar(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    if (!in_attachment_layout || output_images_undefined)
      bar(depthImage.image,
          output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                  : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
          VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          output_images_undefined ? 0 : VK_ACCESS_TRANSFER_READ_BIT,
          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT);
    in_attachment_layout = true;
    present_trace.on_before_cmd_end(presentCmd);
    const VkResult present_end_r = f.vkEndCommandBuffer(presentCmd);
    present_trace.on_cmd_ended(present_end_r);
    check(present_end_r, "end resident present");
    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    const auto shared_sync = dxgi.synchronization();
    si.pNext = dxgi.active() ? &shared_sync : nullptr;
    si.waitSemaphoreCount = dxgi.active() ? 0 : 1;
    si.pWaitSemaphores = &acquired;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &presentCmd;
    si.signalSemaphoreCount = dxgi.active() ? 0 : 1;
    si.pSignalSemaphores = dxgi.active() ? nullptr : &swapRendered[index];
    check(f.vkResetFences(device, 1, &presentFence), "reset present fence");
#if defined(_WIN32)
    if (editor_frame) {
      try {
        editor_submit(si);
        present_trace.on_external_submit_result(VK_SUCCESS, true);
      } catch (...) {
        present_trace.on_external_submit_result(VK_ERROR_UNKNOWN, true);
        throw;
      }
    } else
#endif
    check(present_trace.submit([&] {
            return f.vkQueueSubmit(queue, 1, &si, presentFence);
          }),
          "submit resident present");
    output_images_undefined = false;
    if (dxgi.active()) {
      presentInFlight = true;
      if (vk_trace_.dxgi_present(trace::PresentPath::ResidentDxgi,
                                 present_trace.submission_id(), [&] {
                                   return dxgi.present(bridge_config.vsync);
                                 })) {
        ++presents;
        count_reduced_world_frame();
        ++resident_presents;
      } else {
        frame_has_reduced_world = false;
      }
      return true;
    }
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &swapRendered[index];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain;
    pi.pImageIndices = &index;
    r = vk_trace_.queue_present(
        trace::PresentPath::ResidentWsi, present_trace.submission_id(), index,
        [&] { return f.vkQueuePresentKHR(queue, &pi); });
    if (result) {
      result->completion = std::chrono::duration<double>(
          std::chrono::steady_clock::now().time_since_epoch()).count();
      result->present = r;
    }
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
      ++presents;
      count_reduced_world_frame();
      ++resident_presents;
    } else {
      frame_has_reduced_world = false;
    }
    if (read_strict_pixels && r != VK_SUCCESS) {
      presentInFlight = true; // The command buffer was submitted before WSI failed.
      return false;
    }
    if ((r == VK_ERROR_OUT_OF_DATE_KHR ||
         r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) ||
        r == VK_SUBOPTIMAL_KHR || suboptimal_acquire) {
      if (r != VK_SUBOPTIMAL_KHR && r != VK_ERROR_OUT_OF_DATE_KHR &&
          r != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
        check(r, "present");
#if defined(_WIN32)
      if (editor_.pending) {
        std::uint32_t wait_flags = 0u;
        const std::uint64_t wait_begin = vk_trace_.sample_host_now(wait_flags);
        try {
          editor_wait_present();
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, true);
        } catch (...) {
          vk_trace_.note_external_wait_completed(
              trace::Stream::Present, trace::WaitKind::EditorPresentWait,
              wait_begin, wait_flags, false);
          throw;
        }
      } else
#endif
      {
        check(vk_trace_.wait_fence(
                  trace::Stream::Present, trace::WaitKind::PresentFenceSuboptimal,
                  [&] {
                    return f.vkWaitForFences(device, 1, &presentFence, VK_TRUE,
                                             10000000000ULL);
                  }),
              "wait present");
        vk_trace_.collect_completed(trace::Stream::Present);
      }
      dropSwapchain();
      return true;
    }
    check(r, "present");
    presentInFlight = true;
    if (read_strict_pixels) {
      check(vk_trace_.wait_fence(
                trace::Stream::Present,
                trace::WaitKind::PresentFenceStrictReadback, [&] {
                  return f.vkWaitForFences(device, 1, &presentFence, VK_TRUE,
                                           10000000000ULL);
                }),
            "wait for strict swapchain pixel readback");
      vk_trace_.collect_completed(trace::Stream::Present);
      presentInFlight = false;
      result->pixels = {static_cast<const uint8_t *>(readback.mapped), pixel_bytes};
      result->rgba_pixels = swapFormat == VK_FORMAT_R8G8B8A8_UNORM ||
                            swapFormat == VK_FORMAT_R8G8B8A8_SRGB;
    }
    return true;
#if defined(_WIN32)
    } catch (...) {
      const auto failure = std::current_exception();
      if (requested_editor || editor_.cpu) {
        editor_note_failure(failure);
        editor_rethrow(failure);
      }
      throw;
    }
#endif
  }
  std::uint64_t resident_presents{};
  bool dxgi_presenting() const { return dxgi.active(); }
  void request_presented_bgra_pixel(unsigned x, unsigned y) {
    if (!dxgi.active())
      throw std::runtime_error("Presentation capture requires the DXGI bridge");
    dxgi.request_pixel(x, y);
  }
  std::array<unsigned char, 4> presented_bgra_pixel() {
    if (!dxgi.active())
      throw std::runtime_error(
          "Presented-pixel diagnostics require the DXGI bridge");
    return dxgi.read_pixel();
  }

  // Diagnostic: the resident colour image at the render resolution as a binary
  // PPM.
  void dump_fullres(const char *path) {
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxDump, 0u);
    finish_world();
    settle();
    const VkDeviceSize bytes = VkDeviceSize(rw) * rh * (rgba ? 4 : 2);
    ensure(readback,
           std::max<VkDeviceSize>(bytes, VkDeviceSize(width) * height * 4),
           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxDumpFullres);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin dump");
    aux_trace.on_cmd_began(cmd);
    if (in_attachment_layout || output_images_undefined) {
      barrier(colorImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {rw, rh, 1};
    f.vkCmdCopyImageToBuffer(cmd, colorImage.image,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &c);
    VkMemoryBarrier hb{};
    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr, 0,
                           nullptr);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult dump_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(dump_end_r);
    check(dump_end_r, "end dump");
    check(f.vkResetFences(device, 1, &fence), "reset fence");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &si, fence); }),
          "submit dump");
    output_images_undefined = false;
    check(vk_trace_.wait_fence(
              trace::Stream::Scene, trace::WaitKind::AuxFenceWait, [&] {
                return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                         10000000000ULL);
              }),
          "wait dump");
    vk_trace_.collect_completed(trace::Stream::Scene);
    in_attachment_layout = false;
    FILE *out = std::fopen(path, "wb");
    if (!out)
      return;
    std::fprintf(out, "P6\n%u %u\n255\n", rw, rh);
    const auto *src = static_cast<const unsigned char *>(readback.mapped);
    std::vector<unsigned char> row(size_t(rw) * 3);
    for (unsigned y = 0; y < rh; ++y) {
      for (unsigned x = 0; x < rw; ++x) {
        unsigned char *o = &row[size_t(x) * 3];
        if (rgba) {
          const unsigned char *p = src + (size_t(y) * rw + x) * 4;
          o[0] = p[0];
          o[1] = p[1];
          o[2] = p[2];
        } else {
          const unsigned p = src[(size_t(y) * rw + x) * 2] |
                             src[(size_t(y) * rw + x) * 2 + 1] << 8;
          const auto color = ::platform::rgb565::widen(std::uint16_t(p));
          o[0] = std::uint8_t(color.red);
          o[1] = std::uint8_t(color.green);
          o[2] = std::uint8_t(color.blue);
        }
      }
      std::fwrite(row.data(), row.size(), 1, out);
    }
    std::fclose(out);
  }
  // Capture at physical render resolution, rather than the guest buffer size.
  // Finish world AA and wait for the transfer fence before reading mapped
  // memory.
  void capture_fullres_rgb(std::vector<std::uint8_t> &out_rgb, unsigned &out_w,
                           unsigned &out_h) {
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxCapture, 0u);
    finish_world();
    settle();
    out_w = rw;
    out_h = rh;
    if (!rw || !rh || !colorImage.image) {
      out_rgb.clear();
      return;
    }
    const VkDeviceSize bytes = VkDeviceSize(rw) * rh * (rgba ? 4 : 2);
    ensure(readback,
           std::max<VkDeviceSize>(bytes, VkDeviceSize(width) * height * 4),
           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxCaptureRgb);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin capture");
    aux_trace.on_cmd_began(cmd);
    if (in_attachment_layout || output_images_undefined) {
      barrier(colorImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {rw, rh, 1};
    f.vkCmdCopyImageToBuffer(cmd, colorImage.image,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &c);
    VkMemoryBarrier hb{};
    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr, 0,
                           nullptr);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult cap_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(cap_end_r);
    check(cap_end_r, "end capture");
    check(f.vkResetFences(device, 1, &fence), "reset fence");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &si, fence); }),
          "submit capture");
    output_images_undefined = false;
    check(vk_trace_.wait_fence(
              trace::Stream::Scene, trace::WaitKind::AuxFenceWait, [&] {
                return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                         10000000000ULL);
              }),
          "wait capture");
    vk_trace_.collect_completed(trace::Stream::Scene);
    in_attachment_layout = false;
    const auto *src = static_cast<const unsigned char *>(readback.mapped);
    out_rgb.resize(size_t(rw) * rh * 3);
    for (unsigned y = 0; y < rh; ++y) {
      for (unsigned x = 0; x < rw; ++x) {
        std::uint8_t *o = &out_rgb[(size_t(y) * rw + x) * 3];
        if (rgba) {
          const unsigned char *p = src + (size_t(y) * rw + x) * 4;
          o[0] = p[0];
          o[1] = p[1];
          o[2] = p[2];
        } else {
          const unsigned p = src[(size_t(y) * rw + x) * 2] |
                             (src[(size_t(y) * rw + x) * 2 + 1] << 8);
          const auto color = ::platform::rgb565::widen(std::uint16_t(p));
          o[0] = std::uint8_t(color.red);
          o[1] = std::uint8_t(color.green);
          o[2] = std::uint8_t(color.blue);
        }
      }
    }
  }
  // Return BGRA with the alpha needed to restore a held RGBA frame.
  void capture_fullres_bgra(std::vector<std::uint8_t> &out_rgba,
                            unsigned &out_w, unsigned &out_h) {
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxCapture, 1u);
    finish_world();
    settle();
    out_w = rw;
    out_h = rh;
    if (!rw || !rh || !colorImage.image) {
      out_rgba.clear();
      return;
    }
    const VkDeviceSize bytes = VkDeviceSize(rw) * rh * (rgba ? 4 : 2);
    ensure(readback,
           std::max<VkDeviceSize>(bytes, VkDeviceSize(width) * height * 4),
           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxCaptureBgra);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin capture");
    aux_trace.on_cmd_began(cmd);
    if (in_attachment_layout || output_images_undefined) {
      barrier(colorImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    VkBufferImageCopy c{};
    c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageExtent = {rw, rh, 1};
    f.vkCmdCopyImageToBuffer(cmd, colorImage.image,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &c);
    VkMemoryBarrier hb{};
    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr, 0,
                           nullptr);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult cap_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(cap_end_r);
    check(cap_end_r, "end capture");
    check(f.vkResetFences(device, 1, &fence), "reset fence");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &si, fence); }),
          "submit capture");
    output_images_undefined = false;
    check(vk_trace_.wait_fence(
              trace::Stream::Scene, trace::WaitKind::AuxFenceWait, [&] {
                return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                         10000000000ULL);
              }),
          "wait capture");
    vk_trace_.collect_completed(trace::Stream::Scene);
    in_attachment_layout = false;
    const auto *src = static_cast<const unsigned char *>(readback.mapped);
    out_rgba.resize(size_t(rw) * rh * 4);
    mw34::capture::to_bgra({src, size_t(bytes)}, out_rgba,
                           rgba ? mw34::capture::ColorFormat::rgba8
                                : mw34::capture::ColorFormat::rgb565);
  }
  struct OutputResolution {
    unsigned width{}, height{};
  };
  OutputResolution remaster_resolution() const {
    const unsigned w = bridge_config.remaster_width,
                   h = bridge_config.remaster_height;
    if ((w || h) && (w < 640 || h < 480 || w > 7680 || h > 4320))
      throw std::runtime_error(
          "Remaster output resolution outside 640x480..7680x4320");
    return OutputResolution{w, h};
  }
  unsigned remaster_width() const { return remaster_resolution().width; }
  unsigned remaster_height() const { return remaster_resolution().height; }
  bool widescreen() const {
    return remaster_width() && std::uint64_t(remaster_width()) * 3 >
                                   std::uint64_t(remaster_height()) * 4;
  }
  bool fxaa_enabled() const { return quality_settings.fxaa; }
  bool night_visibility_enabled() const { return bridge_config.night_visibility_gain != 1.f; }
  bool world_filter_enabled() const { return fxaa_enabled() || night_visibility_enabled(); }
  unsigned anisotropy() const { return quality_settings.anisotropy; }
  mw34::display::Samples sample_grid() const {
    return {quality_settings.samples_x, quality_settings.samples_y};
  }
  enum class WorldPromotionReason { world_phase, other };
  void begin_gameplay_world(bool temporal_active = false) {
    temporal_active = temporal_active && !fsr_failed_; // no jitter without FSR to undo it
    world_start_target_allocs_ = target_allocation_count_;
    gameplay_world_open_ = true;
    gameplay_world_drawn_ = false;
    zoom_captured_this_frame_ = false;
    if (bridge_config.temporal_inputs) {
      // Photo rendering has a world boundary but no drawn-camera frame.
      temporal_world_open_ = temporal_active;
      temporal_frame_poisoned_ = false;
      temporal_depth_captured_this_frame_ = false;
      temporal_mask_initialized_this_frame_ = false;
      // An abandoned frame's number is used again by the next one.
      temporal_motion_frame_ = 0;
      for (auto &state : temporal_jitter_) {
        state.latched_this_frame = false;
        state.unjittered_readback_this_frame = false;
      }
      reset_temporal_object_registry();
      reset_temporal_frame_diagnostics();
    }
    // FSR cannot rebuild a world without a drawn camera, such as photo mode's, or after it
    // failed. Such a world is drawn at full size instead of being stretched.
    const bool fsr_is_missing = bridge_config.fsr && !temporal_active;
    if (world_scale_percent() < 100 && !fsr_is_missing)
      reduced_world_phase_ = ReducedWorldPhase::world;
    if (!bridge_config.lens_flare)
      return;
    gameplay_phase_ = GameplayPhase::world;
    quality_world_dirty = false;
    reset_zoom_flare_depth();
  }
  // `cameras` is this frame's camera packet, given only when FSR is on.
  void end_gameplay_world(
      const std::optional<mw34::temporal::DrawnFrame::Packet> &cameras = {}) {
    if (zoom_was_active_ && !zoom_captured_this_frame_) {
      zoom_was_active_ = false;
      ++zoom_close_transitions_;
      log_zoom_vram_stats("zoom_close");
    }
    if (bridge_config.temporal_inputs && temporal_world_open_ && !temporal_frame_poisoned_) {
      // Capture internal-resolution world depth before P1 promotion swaps
      // targets and before 2D HUD draws overwrite output depth at 100% scale.
      capture_temporal_depth();
      temporal_world_open_ = false;
    }
    const bool use_fsr = bridge_config.fsr && cameras && prepare_fsr_inputs(*cameras);
    if (reduced_world_phase_ == ReducedWorldPhase::world) {
      // An early promotion can leave FXAA pending on the output pair.
      // Flare-on FXAA stays with the gameplay phase transition below.
      finish_world(WorldPromotionReason::world_phase);
      reduced_world_phase_ = ReducedWorldPhase::after;
    }
    gameplay_world_open_ = false;
    if (gameplay_phase_ == GameplayPhase::world) {
      gameplay_phase_ = GameplayPhase::hud;
      finish_world();
    }
    if (use_fsr)
      upscale_world_with_fsr(cameras->frame);
    apply_night_visibility();
  }
  void reset_gameplay_world() noexcept {
    gameplay_world_open_ = gameplay_world_drawn_ = false;
    temporal_world_open_ = false;
    // A discarded 100% frame leaves its partly drawn output in place. Use the
    // ordinary promotion to do the same at reduced scale, with no separate
    // layout handling to get wrong when end_gameplay_world was never reached.
    if (worldColor.image &&
        (reduced_world_active || reduced_world_phase_ == ReducedWorldPhase::world)) {
      try {
        select_world_target(false, false, WorldPromotionReason::other);
      } catch (const std::exception &error) {
        MW3_LOG(E, "Could not reset discarded gameplay world: %s\n", error.what());
      } catch (...) {
        MW3_LOG(E, "Could not reset discarded gameplay world\n");
      }
      // At 100%, reset leaves quality_world_dirty unchanged without applying
      // FXAA. Preserve that pending state at reduced scale as well.
      // This frame was not presented: do not let a later presentation count its
      // reduced work. Completed frames retain the marker until presentation.
      frame_has_reduced_world = false;
      discarded_reduced_world = true;
    }
    reduced_world_phase_ = ReducedWorldPhase::outside;
    gameplay_phase_ = GameplayPhase::implicit;
    zoom_captured_this_frame_ = false;
    reset_zoom_flare_depth();
  }
  bool reduced_world_active_for_test() const noexcept { return reduced_world_active; }
  // The buffer the last scene's GPU-expanded 2D shapes were written to.
  VkBuffer screen_2d_buffer_for_test() const noexcept { return screen2dBuffer.buffer; }
  bool zoom_backdrop_resident_for_test() const noexcept {
    const auto &zoom = range_backdrops()[1];
    return zoom.view.present && zoom.resident;
  }
  bool distance_fade_backdrops_valid_for_test() const noexcept {
    const unsigned idx = reduced_world_active ? 1u : 0u;
    const auto &set = range_backdrop_sets[idx];
    return set.depth.image != VK_NULL_HANDLE &&
           set.depth.view != VK_NULL_HANDLE &&
           set.backdrops[0].color.image != VK_NULL_HANDLE &&
           set.backdrops[0].color.view != VK_NULL_HANDLE &&
           set.backdrops[1].color.image != VK_NULL_HANDLE &&
           set.backdrops[1].color.view != VK_NULL_HANDLE;
  }
  // Called before the performance overlay/presentation if no HUD followed the
  // world.
  void finish_world(WorldPromotionReason promotion_reason = WorldPromotionReason::other) {
    select_world_target(false, false, promotion_reason);
    if (gameplay_phase_ == GameplayPhase::world ||
        !fxaa_enabled() || !quality_world_dirty || !colorImage.image)
      return;
    submit_world_filter([this] { record_fxaa(); });
  }
  // Records and submits one full-screen world pass in a submission of its own.
  template <typename Record> void submit_world_filter(Record &&record) {
    if (can_overlap_scenes())
      advance_scene_slot();
    else
      settle();
    trace::VkFrameTrace::ScopedRecord quality_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::SeparateQuality);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset quality pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin quality");
    quality_trace.on_cmd_began(cmd);
    record_wait_for_earlier_scenes();
    record();
    quality_trace.on_before_cmd_end(cmd);
    const VkResult end_r = f.vkEndCommandBuffer(cmd);
    quality_trace.on_cmd_ended(end_r);
    check(end_r, "end quality");
    check(f.vkResetFences(device, 1, &fence), "reset quality fence");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(quality_trace.submit([&] {
            return f.vkQueueSubmit(queue, 1, &si, fence);
          }),
          "submit quality");
    scene_pending = true;
  }
  std::uint64_t fxaa_passes{}, af_samplers{}, mip_levels_uploaded{}, menu_ripple_passes{};
  std::uint64_t night_visibility_passes{};
  std::uint64_t soft_depth_copy_count{}; // depth copies for soft sprite edges (#892)
  std::uint64_t scene_color_copy_count{}; // colour copies for the world rain's glass (#997)
  // Ours (#1003, prototype): terrain that casts sun shadows. The game draws
  // terrain on its CPU path, which only receives the sun shadow map; these
  // world-space copies of the draw-only terrain meshes are drawn into the map
  // as well, so cliffs (and carved rock) shade themselves and the ground.
  // `world` places each copy's centred vertices back in the world.
  struct TerrainShadowCaster {
    ModelGeometry geometry;
    std::array<float, 12> world{};
    // Distance from the centre (world's translation) to the farthest vertex.
    float radius{};
  };
  // Ours (#1011): one draw-only terrain mesh. The loading thread cuts its
  // tiles; its casters are made the first time its mesh matches the game's
  // model in the current world (cc::geometry::TerrainDetail::find) and
  // dropped when it stops matching (another operation's world, a crater), so
  // only the operation being played holds caster memory.
  struct TerrainShadowSource {
    std::shared_ptr<const cc::geometry::DetailSlot> slot;
    bool built{};
    // The mesh the casters were made from. A mesh may be released and
    // loaded again (another world, then this one) between two frames; the
    // casters are made again then rather than kept from the old object.
    std::weak_ptr<const cc::geometry::DetailMesh> built_from;
    // Counts the times the casters were made. It is part of every tile's
    // buffer key, so casters from a reloaded mesh never reuse a resident
    // buffer filled from the earlier one, whatever the file now holds.
    std::uint32_t generation{};
    std::vector<TerrainShadowCaster> tiles;
  };
  void set_terrain_shadow_sources(std::vector<TerrainShadowSource> sources) {
    terrain_shadow_sources_ = std::move(sources);
  }
  void set_lens_flare_sky(bool enabled) {
    flare_sky_requested_ = enabled && bridge_config.lens_flare;
    flare_sky_generation_ = 0;
    flare_history_ready_ = false;
  }
  void draw_lens_flares(const mw34::flare::Frame &frame) {
    render_lens_flare(frame);
  }
  enum class MissionTargetPrepResult {
    ready,
    out_of_device_memory,
  };
  struct MissionTargetConfig {
    unsigned world_scale_percent{100};
    unsigned remaster_width{};
    unsigned remaster_height{};
    unsigned samples_x{1};
    unsigned samples_y{1};
    float scale{1.f};
    bool fxaa{};
    bool lens_flare{};
    bool flare_sky{};
    bool operator==(const MissionTargetConfig &) const = default;
  };
  MissionTargetConfig mission_target_config(bool flare_sky = false) const {
    const auto output = remaster_resolution();
    const auto samples = sample_grid();
    return {world_scale_percent(), output.width, output.height, samples.x, samples.y,
            scale_req, fxaa_enabled(), bridge_config.lens_flare,
            bridge_config.lens_flare && (flare_sky || flare_sky_requested_)};
  }
  MissionTargetPrepResult prepare_mission_targets(unsigned w, unsigned h,
                                                  const MissionTargetConfig &config) {
    if (!w || !h)
      throw std::runtime_error("Vulkan scene renderer: mission target requires nonzero dimensions");
    if (preload_active_ || preload_batch_recording_)
      throw std::runtime_error("Vulkan scene renderer: preparing mission targets during preload");
    if (!device)
      init();
    settle();
    if (active_mission_targets_ && !target_frontend && width == w && height == h &&
        active_mission_config_ == config) {
      if (speculative_mission_targets_ || retained_mission_targets_) {
        (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                         [&] { return f.vkDeviceWaitIdle(device); });
        if (speculative_mission_targets_) {
          destroy_target_set(*speculative_mission_targets_);
          speculative_mission_targets_.reset();
        }
        if (retained_mission_targets_) {
          destroy_target_set(*retained_mission_targets_);
          retained_mission_targets_.reset();
        }
      }
      mission_heap_budget_active_ = true;
      return MissionTargetPrepResult::ready;
    }
    if (retained_mission_targets_ &&
        mission_config_matches_exact(*retained_mission_targets_, w, h, config)) {
      if (speculative_mission_targets_) {
        (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                         [&] { return f.vkDeviceWaitIdle(device); });
        destroy_target_set(*speculative_mission_targets_);
        speculative_mission_targets_.reset();
      }
      mission_heap_budget_active_ = true;
      return MissionTargetPrepResult::ready;
    }
    if (speculative_mission_targets_ &&
        mission_config_matches_exact(*speculative_mission_targets_, w, h, config)) {
      mission_heap_budget_active_ = true;
      return MissionTargetPrepResult::ready;
    }
    // Discard any superseded tentative target set before staging a new
    // candidate, while preserving any active or parked last-working mission set
    // until a successful handoff replaces it.
    if (speculative_mission_targets_) {
      (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                       [&] { return f.vkDeviceWaitIdle(device); });
      destroy_target_set(*speculative_mission_targets_);
      speculative_mission_targets_.reset();
    }
    ScopedTargetSet candidate{*this};
    if (!stage_target_set_with_retry(candidate, w, h, false, true, config, true))
      return MissionTargetPrepResult::out_of_device_memory;
    if (active_mission_targets_ || retained_mission_targets_.has_value())
      speculative_mission_targets_.emplace(std::move(candidate.set));
    else
      retained_mission_targets_.emplace(std::move(candidate.set));
    mission_heap_budget_active_ = true;
    return MissionTargetPrepResult::ready;
  }
  MissionTargetPrepResult prepare_mission_targets(unsigned w, unsigned h) {
    return prepare_mission_targets(w, h, mission_target_config(flare_sky_requested_));
  }
  // Optional target replacement transactions: reuse the same candidate
  // staging/swap path for extent, frontend transitions, supersampling scale
  // and world scale, keeping prior targets and mode intact on OOM.
  MissionTargetPrepResult try_resize_target(unsigned w, unsigned h, bool frontend,
                                            bool require_mission = false) {
    if (!w || !h)
      throw std::runtime_error("Vulkan scene renderer: target requires nonzero dimensions");
    if (preload_active_ || preload_batch_recording_)
      throw std::runtime_error("Vulkan scene renderer: resizing targets during preload");
    if (!device)
      init();
    if (!needs_target_update(w, h, frontend, require_mission))
      return MissionTargetPrepResult::ready;
    const bool preserve_mission =
        !frontend && (active_mission_targets_ || retained_mission_targets_.has_value() ||
                      speculative_mission_targets_.has_value() || require_mission);
    const bool want_flare_sky =
        preserve_mission &&
        ((active_mission_targets_ && active_mission_config_.flare_sky) ||
         (retained_mission_targets_ && retained_mission_targets_->mission_config.flare_sky) ||
         (speculative_mission_targets_ &&
          speculative_mission_targets_->mission_config.flare_sky) ||
         require_mission || flare_sky_requested_);
    const auto config = mission_target_config(want_flare_sky);
    return target_transaction(w, h, frontend, config, preserve_mission, true);
  }
  MissionTargetPrepResult try_set_scale(float s) {
    if (!(s > 0.f) || !std::isfinite(s))
      throw std::runtime_error("Vulkan scene renderer: invalid target scale");
    if (preload_active_ || preload_batch_recording_)
      throw std::runtime_error("Vulkan scene renderer: changing target scale during preload");
    if (!colorImage.image) {
      scale_req = s;
      return MissionTargetPrepResult::ready;
    }
    auto config = active_mission_targets_ ? active_mission_config_ : mission_target_config(false);
    config.scale = s;
    const auto result =
        target_transaction(width, height, target_frontend, config, active_mission_targets_, true);
    if (result == MissionTargetPrepResult::ready)
      scale_req = scale;
    return result;
  }
  MissionTargetPrepResult try_set_world_scale(unsigned percent) {
    if (percent < 50 || percent > 100)
      throw std::runtime_error("--cc-world-scale requires an integer from 50 to 100");
    if (percent < 100 && (quality_settings.samples_x != 1 || quality_settings.samples_y != 1))
      throw std::runtime_error("--cc-world-scale below 100 requires AA off or FXAA, not SSAA");
    if (preload_active_ || preload_batch_recording_)
      throw std::runtime_error("Vulkan scene renderer: changing world scale during preload");
    if (!colorImage.image) {
      bridge_config.world_scale_percent = percent;
      return MissionTargetPrepResult::ready;
    }
    auto config = active_mission_targets_ ? active_mission_config_ : mission_target_config(false);
    config.world_scale_percent = percent;
    const auto result =
        target_transaction(width, height, target_frontend, config, active_mission_targets_, true);
    if (result == MissionTargetPrepResult::ready)
      bridge_config.world_scale_percent = percent;
    return result;
  }
  bool has_usable_targets() const noexcept {
    return device != VK_NULL_HANDLE && colorImage.image != VK_NULL_HANDLE &&
           depthImage.image != VK_NULL_HANDLE && framebuffer != VK_NULL_HANDLE &&
           width > 0 && height > 0 && rw > 0 && rh > 0;
  }
  bool has_usable_mission_targets() const noexcept {
    return has_usable_targets() && !target_frontend && active_mission_targets_;
  }
  bool active_mission_targets_for_test() const noexcept { return active_mission_targets_; }
  bool active_mission_flare_sky_for_test() const noexcept {
    return active_mission_targets_ && active_mission_config_.flare_sky;
  }
  std::uint64_t target_generation() const noexcept { return target_generation_; }
  bool flare_zoom_ready_for_test() const noexcept { return flare_zoom_ready_; }
  bool flare_history_ready_for_test() const noexcept { return flare_history_ready_; }
  unsigned world_scale_percent_for_test() const noexcept {
    return bridge_config.world_scale_percent;
  }
  void discard_speculative_mission_targets() noexcept {
    if (speculative_mission_targets_) {
      if (device)
        (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                         [&] { return f.vkDeviceWaitIdle(device); });
      destroy_target_set(*speculative_mission_targets_);
      speculative_mission_targets_.reset();
    }
    if (!active_mission_targets_ && !retained_mission_targets_)
      mission_heap_budget_active_ = false;
  }
  void release_prepared_mission_targets() noexcept {
    const bool has_canopy_state =
        canopy_field_tex_.image != VK_NULL_HANDLE || canopy_drops_a_.buffer != VK_NULL_HANDLE;
    if (speculative_mission_targets_ || retained_mission_targets_ || has_canopy_state) {
      if (device)
        (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                         [&] { return f.vkDeviceWaitIdle(device); });
      if (speculative_mission_targets_) {
        destroy_target_set(*speculative_mission_targets_);
        speculative_mission_targets_.reset();
      }
      if (retained_mission_targets_) {
        destroy_target_set(*retained_mission_targets_);
        retained_mission_targets_.reset();
      }
      if (has_canopy_state)
        destroy_canopy_state();
    }
    if (!active_mission_targets_)
      mission_heap_budget_active_ = false;
  }
  bool has_prepared_mission_targets() const noexcept {
    return retained_mission_targets_.has_value() || speculative_mission_targets_.has_value();
  }
  bool has_retained_mission_targets() const noexcept {
    return retained_mission_targets_.has_value();
  }
  bool has_speculative_mission_targets() const noexcept {
    return speculative_mission_targets_.has_value();
  }
  bool mission_heap_budget_active() const noexcept {
    return mission_heap_budget_active_;
  }
  std::uint64_t pending_device_local_bytes() const noexcept {
    std::uint64_t total = 0;
    for (unsigned heap = 0; heap < memory.memoryHeapCount; ++heap)
      if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        total += pending_heap_reservations_.pending_bytes(heap);
    return total;
  }
  void capture_zoom_flare_depth(bool before_zoom, const std::array<float, 4> &bounds) {
    if (gameplay_phase_ != GameplayPhase::world || !bridge_config.lens_flare)
      return;
    if (before_zoom)
      reset_zoom_flare_depth();
    if (!depthImage.image || target_frontend)
      return;
    const auto allocs_before = target_allocation_count_;
    if (before_zoom) {
      if (!copy_zoom_flare_depth(zoom_main_depths_, zoom_main_depth_target_,
                                 TargetFaultKind::zoom_main_depth))
        return;
      if (target_allocation_count_ > allocs_before)
        zoom_target_alloc_growth_ += target_allocation_count_ - allocs_before;
      flare_zoom_bounds_ = bounds;
      flare_zoom_started_ = true;
    } else if (flare_zoom_started_) {
      if (!copy_zoom_flare_depth(zoom_pass_depths_, zoom_pass_depth_target_,
                                 TargetFaultKind::zoom_pass_depth))
        return;
      if (target_allocation_count_ > allocs_before)
        zoom_target_alloc_growth_ += target_allocation_count_ - allocs_before;
      flare_zoom_ready_ = true;
      flare_zoom_started_ = false;
      zoom_captured_this_frame_ = true;
      if (!zoom_was_active_) {
        zoom_was_active_ = true;
        ++zoom_open_transitions_;
        zoom_session_start_target_allocs_ = world_start_target_allocs_;
        log_zoom_vram_stats("zoom_open");
      }
    }
  }
  std::array<std::uint64_t, 64> hud_keys_;
  std::uint32_t hud_count_ = 0;
  std::uint64_t hud_id_ = 0;
  bool hud_protected(std::uint64_t key) const noexcept {
    for (std::uint32_t i = 0; i < hud_count_; ++i) {
      if (hud_keys_[i] == key) {
        return true;
      }
    }
    return false;
  }

  void retire_hud(std::uint64_t id) {
    if (id == 0 || id != hud_id_) {
      return;
    }
    settle();
    hud_id_ = 0;
    hud_count_ = 0;
    reserved_hud_upload_ = 0;
  }

  bool reserve_hud(std::uint64_t id, const std::vector<TextureRef> &references) noexcept {
    if (preload_active_ || id == 0 || hud_id_ != 0 || references.empty() ||
        references.size() > hud_keys_.size() || !texUpload.buffer || !texUpload.mapped) {
      return false;
    }
    VkDeviceSize remaining = texUpload.size;
    for (const auto &r : references) {
      if (!r.width || !r.height || r.width > remaining / 4 / r.height) {
        return false;
      }
      remaining -= VkDeviceSize(r.width) * r.height * 4;
      if (textures_awaiting_pixels_.count(r.key) || texture_retry_at_.count(r.key)) {
        return false;
      }
      auto it = textures.find(r.key);
      if (it == textures.end() || !it->second.image || it->second.width != r.width ||
          it->second.height != r.height || it->second.pack != mw34::texture_staging::Pack16::none) {
        return false;
      }
    }
    const VkDeviceSize hud_bytes = texUpload.size - remaining;
    if (!reserve_hud_upload_in_spare_slots(hud_bytes))
      return false;
    hud_id_ = id;
    hud_count_ = 0;
    for (const auto &r : references) {
      hud_keys_[hud_count_++] = r.key;
    }
    return true;
  }

  void prepare_canvas_textures(const std::vector<TextureRef> &references) {
      cc_mw3_re::frame_trace::ScopedEvent canvas_trace(
          cc_mw3_re::frame_trace::EventKind::Scope, false,
          cc_mw3_re::frame_trace::active_recorder(),
          trace::kVkScopePrepareCanvasTextures,
          static_cast<std::uint32_t>(references.size()));
      // No commands reference these allocations yet. Settle earlier GPU work
      // before resizing shared staging storage or replacing an image.
      if (!device)
          init();
      settle();
      VkDeviceSize upload_bytes = 0;
      for (const auto &reference : references)
          upload_bytes += VkDeviceSize(reference.width) * reference.height * 4;
      Buffer replacement;
      std::vector<std::uint64_t> allocated_keys;
      const auto release_buffer = [this](Buffer &buffer) {
          if (buffer.buffer)
              f.vkDestroyBuffer(device, buffer.buffer, nullptr);
          if (buffer.memory)
              release_memory(device, buffer.memory, nullptr);
          buffer = {};
      };
      try {
          // Keep the previous staging buffer usable if a larger optional upload fails.
          if (texUpload.size < upload_bytes)
              ensure(replacement, upload_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
          for (const auto &reference : references) {
              auto &texture = textures[reference.key];
              // A canvas stays RGBA8 (#518): a 16-bit image made for this key
              // before it became a canvas is remade here, not mid-frame.
              if (texture.image && texture.width == reference.width &&
                  texture.height == reference.height &&
                  texture.pack == mw34::texture_staging::Pack16::none) {
                  continue;
              }
              destroy(texture);
              // Track before create(): a failed allocation can own partial resources.
              allocated_keys.push_back(reference.key);
              create(texture, reference.width, reference.height, TextureSource::canvas,
                     mw34::texture_staging::Pack16::none, false);
          }
      } catch (...) {
          for (const auto key : allocated_keys)
              destroy(textures.at(key));
          release_buffer(replacement);
          throw;
      }
      if (replacement.buffer) {
          release_buffer(texUpload);
          texUpload = replacement;
      }
  }
  std::uint64_t emission_draw_records{}, emission_payloads{};
  // Query the actual scene/presenter device, avoiding a throwaway render device
  // when enhanced texture banks need dimensions beyond the original 256 cap.
  unsigned
  max_texture_dimension(cc_mw3_re::platform::NativeWindowHandle window) {
    // The explicit bridge selects by adapter identity and needs no WSI window.
    if (!device && bridge_config.dxgi_present)
      init();
    if (!device) {
      // Capability queries can precede the first Flip. Select against the
      // actual window now, before texture banks bind us to an adapter.
      if (surface_source.create
              ? (window != nullptr)
              : cc_mw3_re::platform::is_window_valid(window)) {
        child = surface_source.create
                    ? nullptr
                    : cc_mw3_re::platform::make_present_child(window);
        if (!child && !surface_source.create)
          throw std::runtime_error(
              "Cannot create Vulkan capability-query window");
        presentParent = window;
        init(surface_source.create ? window : child);
      } else {
        return unbound_texture_dimension();
      }
    }
    if (!device)
      throw std::runtime_error(
          "Vulkan device unavailable for enhanced texture capabilities");
    VkPhysicalDeviceProperties p{};
    f.vkGetPhysicalDeviceProperties(gpu, &p);
    return p.limits.maxImageDimension2D;
  }
  // Call after max_texture_dimension(), which chooses the GPU. Throws mw34::fsr::Unavailable
  // when FSR is wanted and cannot run there.
  void check_upscaler() { require_working_fsr(); }
  bool gpu_models() const { return use_gpu_models; }
  bool use_native_geometry{};
  std::uint64_t retired_model_buffers{};
  std::uint64_t model_uploads{}, model_uploaded_bytes{}, model_draws{},
      world_gpu_draws{}, effect_light_peak{}, fixture_light_peak{};
  // The last rendered scene's tiled-light bookkeeping (checks): views registered for
  // tiled lists, draws shaded by every effect light (overflow or unusable view), and
  // each draw's mode (0 no effect lights, 1 its tiled view, 2 every effect light).
  std::uint64_t tiled_views_last{}, tiled_all_light_draws_last{};
  std::vector<std::uint8_t> tiled_draw_modes_last;
  std::uint64_t normal_draws{};
  std::uint64_t height_uploads{}, height_uploaded_bytes{}, height_cache_hits{},
      height_retired_images{}, height_draws{};
  std::uint64_t presents{};
  bool presentInFlight{};
  // True when the cached texture for this guest surface already holds content
  // version `hash` at this size.
  bool current(std::uint64_t key, std::uint64_t hash, unsigned w,
               unsigned h) const {
    auto it = textures.find(key);
    return it != textures.end() && it->second.valid &&
           it->second.hash == hash && it->second.width == w &&
           it->second.height == h;
  }
  // Lazy residency (provider MW34_LAZY_RT): with upload_in false the target
  // images keep the content of the previous scene (no guest upload); with
  // readback_out false nothing is copied back and the images stay in attachment
  // layout until readback() copies them out on demand.
  bool in_attachment_layout{};
  bool frontend_canvas() const { return target_frontend; }
  float current_scale() const { return scale; }
  void request_scale(float s) { scale_req = s; }
  std::uint64_t readbacks{}, target_uploads{};
  // Successful DXGI/WSI presents (including WSI suboptimal) with pending reduced world work.
  // Failed DXGI/WSI presents and world-target destruction discard that pending work.
  std::uint64_t reduced_world_frames{};
  std::uint64_t reduced_world_scenes{}, world_promotions{}, world_phase_promotions{},
      other_promotions{};
  // Times a set of range backdrop images was destroyed, by a target resize or teardown.
  // It must not grow from frame to frame while the target sizes stay the same.
  std::uint64_t range_backdrop_releases{};
  // Scene dimensions stay in output pixels when SSAA or world scaling changes the raster.
  unsigned scene_width() const { return width; }
  unsigned scene_height() const { return height; }
  unsigned raster_width() const { return rw; }
  unsigned raster_height() const { return rh; }
  // A scene without copy-back is not waited for; the next scene or copy-back
  // waits before reusing the command pool, upload, vertex and descriptor
  // resources, so the game computes the next scene while the GPU renders this
  // one.
  bool scene_pending{};
  const bool profile_cpu;
  const bool profile_gpu;
  mw34::timing::GpuResourceTiming gpu_resource_timing_{};
  mw34::timing::PeriodicReportGate texture_memory_report_gate_{};
  VkQueryPool profile_queries{};
  bool profile_queries_pending{};
  unsigned profile_timestamp_bits{};
  float profile_timestamp_period{};
  std::uint64_t profile_gpu_ticks{}, profile_gpu_submissions{},
      profile_wait_ticks{};
  trace::VkFrameTrace vk_trace_{};
  trace::VkFrameTrace::RecordHandle preload_trace_handle_{};
  void collect_profile_queries() {
    if (!profile_queries_pending)
      return;
    std::uint64_t values[2]{};
    // The scene fence (or shutdown device-idle) completed before this read.
    check(f.vkGetQueryPoolResults(device, profile_queries, 0, 2, sizeof values,
                                  values, sizeof(std::uint64_t),
                                  VK_QUERY_RESULT_64_BIT),
          "completed scene timestamp results");
    const auto mask = profile_timestamp_bits == 64
                          ? ~std::uint64_t{}
                          : (std::uint64_t{1} << profile_timestamp_bits) - 1;
    profile_gpu_ticks += (values[1] - values[0]) & mask;
    ++profile_gpu_submissions;
    profile_queries_pending = false;
  }
  std::atomic<std::uint64_t> native_alpha_fence_waits_{}, native_alpha_host_readbacks_{};
  std::atomic<std::uint64_t> native_alpha_models_{}, native_alpha_batches_{},
      native_alpha_scenes_{};
  bool native_alpha_recording_{};
  void settle() {
    ++full_waits_;
    wait_spare_slots();
    if (!scene_pending) {
        native_alpha_inflight_.clear();
        drain_native_alpha_retirements();
        return;
    }
    sdlfe::CpuInterval interval(profile_cpu ? &profile_wait_ticks : nullptr);
    {
      mw34::timing::ScopedDuration wait_timer(
          preload_batch_inflight_ && gpu_resource_timing_.enabled
              ? &preload_wait_nanoseconds_
              : nullptr);
      if (native_alpha_recording_)
          ++native_alpha_fence_waits_;
      check(vk_trace_.wait_fence(
                trace::Stream::Scene, trace::WaitKind::SceneFenceSettle, [&] {
                  return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                           10000000000ULL);
                }),
            "wait previous scene");
    }
    collect_profile_queries();
    collect_native_alpha_queries();
    if (cc::geometry::alpha::profile::enabled() && native_alpha_scenes_ % 600 == 0 &&
        native_alpha_scenes_ != native_alpha_last_profile_scene_)
        report_native_alpha_profile();
    vk_trace_.collect_completed(trace::Stream::Scene);
    scene_pending = false;
    native_alpha_inflight_.clear();
    drain_native_alpha_retirements();
    if (preload_batch_inflight_)
      complete_preload_batch();
  }
    // Finish immutable uploads during loading so first-visible draws reuse the cache.
    bool preload_model_geometry(const ModelGeometry &geometry) {
        require_preload();
        mw34::timing::ScopedDuration geometry_timer(
            gpu_resource_timing_.enabled ? &preload_geometry_nanoseconds_ : nullptr);
        if (preload_stopped_)
            return false;
        const auto existing = model_buffers.find(geometry.key);
        if (existing != model_buffers.end() &&
            (existing->second.uploaded || pending_model(geometry.key))) {
            model_buffer(geometry); // Keep immutable identity validation.
            return true;
        }
        const VkDeviceSize bytes = geometry.vertices.size() * sizeof(ModelVertex) +
                                   (geometry.indices.size() + geometry.bone_indices.size()) *
                                       sizeof(std::uint32_t);
        if (!admit_preload_bytes(bytes))
            return false;
        try {
            if (pending_preload_models_.size() == pending_preload_models_.capacity())
                pending_preload_models_.reserve(
                    std::max<std::size_t>(16, pending_preload_models_.size() * 2));
            auto &buffer = model_buffer(geometry, true);
            ensure(texUpload, preload_batch_cap_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
            auto *destination = static_cast<unsigned char *>(texUpload.mapped) + preload_texture_bytes_;
            const auto vertex_bytes = geometry.vertices.size() * sizeof(ModelVertex);
            std::memcpy(destination, geometry.vertices.data(), vertex_bytes);
            if (!geometry.bone_indices.empty())
                std::memcpy(destination + vertex_bytes, geometry.bone_indices.data(),
                            geometry.bone_indices.size() * sizeof(std::uint32_t));
            if (buffer.indices.buffer)
                std::memcpy(destination + buffer.local.size, geometry.indices.data(),
                            size_t(buffer.indices.size));
            pending_preload_models_.push_back(geometry.key);
            begin_preload_batch();
            VkBufferCopy vertex_copy{preload_texture_bytes_, 0, buffer.local.size};
            f.vkCmdCopyBuffer(cmd, texUpload.buffer, buffer.local.buffer,
                             1, &vertex_copy);
            if (buffer.indices.buffer) {
                VkBufferCopy index_copy{preload_texture_bytes_ + buffer.local.size, 0,
                                        buffer.indices.size};
                f.vkCmdCopyBuffer(cmd, texUpload.buffer,
                                 buffer.indices.buffer, 1, &index_copy);
            }
            VkMemoryBarrier memory_barrier{};
            memory_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            memory_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            memory_barrier.dstAccessMask =
                VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                VK_ACCESS_SHADER_READ_BIT;
            f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                  VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                                      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1,
                                  &memory_barrier, 0, nullptr, 0, nullptr);
            preload_texture_bytes_ += bytes;
            account_preload_bytes(bytes);
            return true;
        } catch (const PreloadBudgetFailure &) {
            discard_model_buffer(geometry.key);
            stop_preload(VK_SUCCESS);
        } catch (const PreloadAllocationFailure &failure) {
            discard_model_buffer(geometry.key);
            stop_preload(failure.result);
        } catch (const std::bad_alloc &) {
            pending_preload_models_.erase(
                std::remove(pending_preload_models_.begin(), pending_preload_models_.end(),
                            geometry.key), pending_preload_models_.end());
            discard_model_buffer(geometry.key);
            stop_preload(VK_ERROR_OUT_OF_HOST_MEMORY);
        }
        return false;
    }

    // Warmup a single texture on the GPU before interactive gameplay without
    // modifying render targets, camera history, or draw state.
    bool preload_texture(const TextureRef &texture_ref) {
        require_preload();
        if (preload_stopped_)
            return false;
        if (!texture_ref.width || !texture_ref.height)
            throw std::runtime_error(
                "Vulkan scene renderer: preload texture requires nonzero dimensions");
        for (const auto &pending : pending_preload_textures_) {
            if (pending.key != texture_ref.key)
                continue;
            if (pending.hash == texture_ref.hash && pending.width == texture_ref.width &&
                pending.height == texture_ref.height)
                return true;
            // A second version must not overwrite an image referenced by this batch.
            flush_preload();
            break;
        }
        if (texture_completed(texture_ref.key, texture_ref.hash,
                              texture_ref.width, texture_ref.height))
            return true;
        // #518: the content's 16-bit format picks the storage before staging is sized.
        // A reference without its pixels reaches the "without pixels" throw below.
        const std::size_t texel_count = std::size_t(texture_ref.width) * texture_ref.height;
        const bool has_pixels = (texture_ref.format == TexFormat::rgba8888
                                     ? texture_ref.pixels32.size()
                                     : texture_ref.pixels.size()) == texel_count;
        mw34::texture_staging::Pack16Choice storage{};
        if (has_pixels) {
            const auto existing = textures.find(texture_ref.key);
            storage = choose_storage(mw34::texture_staging::Pack16Rule::from_content,
                                     existing == textures.end() ? nullptr : &existing->second,
                                     texture_ref);
        }
        const VkDeviceSize texture_bytes = mw34::texture_staging::staged_bytes(
            texture_ref.width, texture_ref.height, storage.pack);
        if (!admit_preload_bytes(texture_bytes))
            return false;
        try {
            if (pending_preload_textures_.size() == pending_preload_textures_.capacity())
                pending_preload_textures_.reserve(
                    std::max<std::size_t>(16, pending_preload_textures_.size() * 2));
            auto &cached_texture = textures[texture_ref.key];
            // A format change remakes the image the way a size change does.
            const bool needs_image_allocation = !cached_texture.image ||
                                                cached_texture.width != texture_ref.width ||
                                                cached_texture.height != texture_ref.height ||
                                                storage.recreate;
            const bool needs_upload = needs_image_allocation ||
                                      cached_texture.hash != texture_ref.hash ||
                                      !cached_texture.valid;
            if (!needs_upload)
                return true;

            std::uint64_t next_source_rgb565_hash = 0;
            std::uint64_t next_source_rgba8_hash = 0;
            {
                mw34::timing::ScopedDuration texture_allocation_timer(
                    gpu_resource_timing_.texture_upload_target());
                const std::size_t expected_pixel_count =
                    std::size_t(texture_ref.width) * texture_ref.height;
                if (texture_ref.format == TexFormat::rgba8888) {
                    if (texture_ref.pixels32.size() != expected_pixel_count)
                        throw std::runtime_error(
                            "Vulkan scene renderer: changed texture without pixels");
                } else if (texture_ref.format == TexFormat::rgb565 ||
                           texture_ref.format == TexFormat::argb1555 ||
                           texture_ref.format == TexFormat::argb4444) {
                    if (texture_ref.pixels.size() != expected_pixel_count)
                        throw std::runtime_error(
                            "Vulkan scene renderer: changed texture without pixels");
                } else {
                    throw std::runtime_error(
                        "Vulkan scene renderer: unsupported preload texture format");
                }
                mw34::timing::ScopedDuration hash_timer(
                    gpu_resource_timing_.enabled ? &preload_hash_nanoseconds_ : nullptr);
                if (bridge_config.parallax_materials) {
                    if (texture_ref.format == TexFormat::rgba8888) {
                        const auto *pixels = reinterpret_cast<const unsigned char *>(
                            texture_ref.pixels32.data());
                        next_source_rgb565_hash =
                            mw34::materials::canonical_upload_key(
                                texture_ref.width, texture_ref.height, pixels, 1)
                                .hash;
                        next_source_rgba8_hash = mw34::materials::normal_hash(
                            pixels, texture_ref.pixels32.size() * 4);
                    } else if (texture_ref.format == TexFormat::rgb565) {
                        next_source_rgb565_hash = mw34::materials::normal_hash(
                            texture_ref.pixels.data(), texture_ref.pixels.size() * 2);
                    }
                }
            }
            {
                mw34::timing::ScopedDuration texture_allocation_timer(
                    gpu_resource_timing_.texture_upload_target());
                mw34::timing::ScopedDuration allocation_timer(
                    gpu_resource_timing_.enabled ? &preload_image_nanoseconds_ : nullptr);
                if (cached_texture.image && needs_image_allocation)
                    destroy(cached_texture);
                if (!cached_texture.image)
                    create(cached_texture, texture_ref.width, texture_ref.height,
                           texture_ref.source, storage.pack);
                // A key the frontend reuses for another kind of texture keeps its image.
                cached_texture.source = texture_ref.source;
            }

            {
                mw34::timing::ScopedDuration texture_staging_timer(
                    gpu_resource_timing_.texture_upload_target());
                mw34::timing::ScopedDuration staging_timer(
                    gpu_resource_timing_.enabled ? &preload_staging_nanoseconds_ : nullptr);
                // Allocate once, then reuse disjoint slices until the batch fence completes.
                ensure(texUpload, preload_batch_cap_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
                auto *staging_destination =
                    static_cast<unsigned char *>(texUpload.mapped) + preload_texture_bytes_;
                if (texture_ref.format == TexFormat::rgba8888) {
                    mw34::texture_staging::stage_rgba8(staging_destination,
                                                       texture_ref.pixels32.data(),
                                                       texture_ref.pixels32.size(),
                                                       cached_texture.pack);
                } else {
                    stage_16bit(staging_destination, texture_ref);
                }
            }

            {
                mw34::timing::ScopedDuration texture_record_timer(
                    gpu_resource_timing_.texture_upload_target());
                mw34::timing::ScopedDuration record_timer(
                    gpu_resource_timing_.enabled ? &preload_record_nanoseconds_ : nullptr);
                pending_preload_textures_.push_back(
                    {texture_ref.key, texture_ref.hash, next_source_rgb565_hash,
                     next_source_rgba8_hash, texture_ref.width, texture_ref.height});
                begin_preload_batch();
                barrier(cached_texture.image,
                        cached_texture.valid
                            ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                            : VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        cached_texture.valid ? VK_ACCESS_SHADER_READ_BIT : 0,
                        VK_ACCESS_TRANSFER_WRITE_BIT,
                        cached_texture.valid
                            ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                            : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 0,
                        cached_texture.levels);
                copyIn(texUpload.buffer, preload_texture_bytes_, cached_texture.image, texture_ref.width,
                       texture_ref.height, VK_IMAGE_ASPECT_COLOR_BIT);
                const auto previous_mip_uploads = mip_levels_uploaded;
                generate_mips(cached_texture);
                // generate_mips records commands; preload counters describe completion.
                mip_levels_uploaded = previous_mip_uploads;
            }
            preload_texture_bytes_ += texture_bytes;
            account_preload_bytes(texture_bytes);
            return true;
        } catch (const PreloadBudgetFailure &) {
            stop_preload(VK_SUCCESS);
        } catch (const PreloadAllocationFailure &failure) {
            stop_preload(failure.result);
        } catch (const std::bad_alloc &) {
            pending_preload_textures_.erase(
                std::remove_if(pending_preload_textures_.begin(), pending_preload_textures_.end(),
                               [&](const PendingPreloadTexture &pending) {
                                   return pending.key == texture_ref.key;
                               }), pending_preload_textures_.end());
            stop_preload(VK_ERROR_OUT_OF_HOST_MEMORY);
        }
        const auto failed = textures.find(texture_ref.key);
        if (failed != textures.end()) {
            destroy(failed->second);
            textures.erase(failed);
        }
        // Earlier queued copies still own their staging slices until finalization.
        if (pending_preload_textures_.empty() && pending_preload_models_.empty())
            destroy_buffer(texUpload);
        return false;
    }

  // Record uploads, ordered clears/draws, and optional copy-back as one
  // submission. settle() protects the reusable staging buffers, descriptors and
  // command pool. With copy-back disabled, the GPU may still be working when
  // this call returns.
  void render(Scene &s, bool upload_in = true, bool readback_out = true) {
    if (preload_active_ || preload_batch_recording_)
      throw std::runtime_error("Vulkan scene renderer: rendering during preload");
    overlap_scene_ = can_overlap_scene(s, upload_in, readback_out);
    if (overlap_scene_)
      advance_scene_slot();
    else
      settle();
    drain_native_alpha_retirements();
    retire_height_images();
    ++render_frame_;
    // Reset first so a frame that returns before the palette upload reports none.
    frame_skin_bones_ = 0;
    // Stamp before any part of this frame can free (range backdrop captures
    // render first); its captures and batches reuse this scene's resources.
    mark_used_this_frame(s);
    // The previous GPU submission has completed. Indexed geometry owns no
    // live engine pointers and can retire once its source and packets expire.
    for (auto it = model_buffers.begin(); it != model_buffers.end();) {
      auto &buffer = it->second;
      if (!buffer.index_count || !buffer.source.expired()) {
        ++it;
        continue;
      }
      wait_spare_slots_before_destroy();
      for (Buffer *allocation : {&buffer.local, &buffer.staging,
                                 &buffer.indices, &buffer.index_staging}) {
        if (allocation->buffer)
          f.vkDestroyBuffer(device, allocation->buffer, nullptr);
        if (allocation->memory)
          release_memory(device, allocation->memory, nullptr);
      }
      sunChecked.erase(it->first);
      ++retired_model_buffers;
      it = model_buffers.erase(it);
    }
    if (!device)
      init();
    // #521: at most once a second; every frame renders here, shown or not. After
    // init(), so the first snapshot sees the heaps and the test hang has a device.
    refresh_health_snapshot();
    if (needs_target_update(s.width, s.height, s.frontend_canvas))
      target(s.width, s.height, s.frontend_canvas);
    s.pom_rgba8.clear();
    s.pom_depth32.clear();
    if (s.pom_diagnostic_mode > 1 ||
        (s.pom_diagnostic_mode && !s.pom_raw_readback) ||
        (s.pom_raw_readback &&
         (!readback_out || !require_rgba8 || !rgba || quality_settings.samples_x != 1 ||
          quality_settings.samples_y != 1 || fxaa_enabled() || rw != width || rh != height)))
      throw std::runtime_error("POM raw capture requires linear RGBA8, single sample and readback");
    if (bridge_config.temporal_inputs) {
      if (s.frontend_canvas)
        invalidate_camera_history(mw34::temporal::Reset::transition);
      if (upload_in && !(leading_full_clear(s) & 1)) {
        if (temporal_world_open_)
          poison_temporal_frame(mw34::temporal::Reset::external_write);
        else
          invalidate_camera_history(mw34::temporal::Reset::external_write);
      }
      if (s.guest_surface_write) {
        // A complete clear before this frame's first world draw is
        // normal frame initialization. Partial/interleaved fills are
        // unsupported temporal writes and poison this frame.
        bool initial_clear =
            !temporal_world_written_ && s.draws.empty() && !s.clears.empty();
        for (const auto &clear : s.clears) {
          initial_clear &=
              clear.flags && !(clear.flags & ~3U) && clear.rects.size() == 1;
          if (clear.rects.size() == 1) {
            const auto &rectangle = clear.rects[0];
            initial_clear &= rectangle.offset.x == 0 &&
                             rectangle.offset.y == 0 &&
                             rectangle.extent.width == s.width &&
                             rectangle.extent.height == s.height;
          }
        }
        if (!initial_clear) {
          if (temporal_world_open_)
            poison_temporal_frame(mw34::temporal::Reset::external_write);
          else
            invalidate_camera_history(mw34::temporal::Reset::external_write);
        }
      }
      // Camera samples arrive in a separate owned frame packet. Per-draw
      // observation cannot distinguish a blended frame from its many scenes.
      for (const auto& draw : s.draws)
        temporal_world_written_ |= draw.producer_view.present &&
            (draw.producer_view.purpose == ::platform::ProducerPurpose::MainWorld ||
             draw.producer_view.purpose == ::platform::ProducerPurpose::WorldZoom);
    }
    apply_atmosphere(s, lighting_settings);
    capture_range_backdrops(s, upload_in, readback_out);
    render_scene(s, upload_in, readback_out);
    // With MW3_CC_RESOURCE_TIMING=1, the texture memory line every 3 s of play (#518).
    if (texture_memory_report_gate_.should_report(gpu_resource_timing_.enabled,
                                                  std::chrono::steady_clock::now(),
                                                  std::chrono::seconds(3)))
      log_texture_memory("periodic");
  }

private:
  bool frame_has_reduced_world{};
  void count_reduced_world_frame() {
    if (frame_has_reduced_world) {
      ++reduced_world_frames;
      frame_has_reduced_world = false;
    }
  }
  void render_scene(Scene &s, bool upload_in, bool readback_out) {
    if (!overlap_scene_)
      settle();
    else if (scene_pending) // render() took a set, and the sky backdrop has used it.
      advance_scene_slot();
    if (!device)
      init();
    if (needs_target_update(s.width, s.height, s.frontend_canvas))
      target(s.width, s.height, s.frontend_canvas);
    const bool select_scene_target = !recording_backdrop && worldColor.image;
    if (select_scene_target) {
      const bool inside_gameplay_world = reduced_world_phase_ == ReducedWorldPhase::world;
      const bool must_use_output_target =
          !inside_gameplay_world || s.guest_surface_write || readback_out || s.frontend_canvas;
      const bool starts_reduced_world = !must_use_output_target && (leading_full_clear(s) & 1);
      if (must_use_output_target) {
        select_world_target(false, false, WorldPromotionReason::other);
      } else if (starts_reduced_world) {
        quality_world_dirty = false;
        select_world_target(true, upload_in, WorldPromotionReason::other);
      }
      if (!overlap_scene_)
        settle();
      else if (scene_pending) // Changing the target has used the set.
        advance_scene_slot();
    }
    if (upload_in)
      quality_world_dirty = false;
    const VkDeviceSize pixels = VkDeviceSize(width) * height;
    // The host-side buffers carry pixels only for an upload or a readback; a
    // GPU-resident scene leaves them empty.
    if ((upload_in || readback_out) &&
        (s.color.size() != pixels || s.depth.size() != pixels))
      throw std::runtime_error("Scene buffers do not match the target");
    const VkDeviceSize colorBytes = pixels * (rgba ? 4 : 2),
                       depthOffset = mw34::depth::offset(size_t(colorBytes)),
                       depthBytes = pixels * sizeof(float);
    ensure(upload, depthOffset + depthBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    ensure(readback, depthOffset + VkDeviceSize(rw) * rh * sizeof(float),
           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    ensure(vertexBuffer, std::max<VkDeviceSize>(s.vertices.size(), 32),
           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    auto *up = static_cast<unsigned char *>(upload.mapped);
    if (upload_in)
      ++target_uploads;
    if (!upload_in) {
    } else if (rgba) {
      // The guest frame is RGB565: widen it into the RGBA8 target through the
      // same table copy as 16-bit texture inputs (format 0, RGB565).
      mw34::texture_staging::copy(up, s.color.data(), std::size_t(pixels), 0);
    } else
      std::memcpy(up, s.color.data(), colorBytes);
    if (upload_in)
      mw34::depth::upload(up + depthOffset, s.depth.data(), size_t(pixels));
    // Ours (#997): a lightning flash briefly lights the world in place of the
    // sun, from the strike's direction, so its shadows fall away from it; the
    // whole sky and the fill light brighten with it.
    const mw34::sun::Settings environment =
        mw34::world_rain::with_lightning(lighting_settings, s.lightning);

    if (!s.vertices.empty())
      std::memcpy(vertexBuffer.mapped, s.vertices.data(), s.vertices.size());
    const VkDeviceSize screen2dBytes = std::max<VkDeviceSize>(
        VkDeviceSize(s.screen_2d_records.size()) *
            sizeof(cc::geometry::Screen2DRecord),
        sizeof(cc::geometry::Screen2DRecord));
    ensure(screen2dBuffer, screen2dBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    if (!s.screen_2d_records.empty())
      std::memcpy(screen2dBuffer.mapped, s.screen_2d_records.data(),
                  s.screen_2d_records.size() *
                      sizeof(cc::geometry::Screen2DRecord));
    const auto vertex_count = s.vertices.size() / 32;
    ensure(fogBuffer, std::max<VkDeviceSize>(vertex_count * 16, 16),
           VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    // Zero only what this submission can fetch: ensure() keeps the largest allocation, so clearing
    // fogBuffer.size would rewrite a past peak on every small HUD or clear-only frame.
    std::memset(fogBuffer.mapped, 0, size_t(std::max<VkDeviceSize>(vertex_count * 16, 16)));
    for (const auto &draw : s.draws) {
      if (!draw.raw_fog)
        continue;
      if (draw.raw_fog->size() != draw.count || draw.first > vertex_count ||
          draw.count > vertex_count - draw.first)
        throw std::runtime_error("Clipped raw-fog range mismatch");
      std::memcpy(static_cast<unsigned char *>(fogBuffer.mapped) + size_t(draw.first) * 16,
                  draw.raw_fog->data(), size_t(draw.count) * 16);
    }
    if (lighting_settings.enabled) {
      const auto count = s.vertices.size() / 32;
      ensure(normalBuffer, std::max<VkDeviceSize>(count * 12, 12),
             VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
      std::memset(normalBuffer.mapped, 0, size_t(normalBuffer.size));
      for (const auto &draw : s.draws) {
        if (!draw.lit_normals)
          continue;
        if (draw.lit_normals->size() != draw.count || draw.first > count ||
            draw.count > count - draw.first)
          throw std::runtime_error("Clipped smooth-normal range mismatch");
        std::memcpy(static_cast<unsigned char *>(normalBuffer.mapped) +
                        size_t(draw.first) * 12,
                    draw.lit_normals->data(), size_t(draw.count) * 12);
      }
    }
    // Collect each immutable geometry upload once even if several instances use
    // it. std::map keeps pointers stable while additional model entries are
    // inserted.
    std::vector<ModelBuffer *> model_pending;
    for (const auto &d : s.draws)
      if (d.model) {
        if (!gpu_models() || !d.model->geometry)
          throw std::runtime_error(
              "GPU model draw without the enabled model path");
        ModelBuffer *b = model_buffer_or_skip(*d.model->geometry);
        if (b && !b->uploaded &&
            std::find(model_pending.begin(), model_pending.end(), b) == model_pending.end())
          model_pending.push_back(b);
      }
    // Terrain shadow casters upload once their mesh matches the world, on a
    // frame with sun shadows.
    // The loading thread has cut the tiles (#1011); turning them into
    // caster vertices and staging them is spread over frames, at most
    // kTerrainShadowCornersPerFrame corners a frame (and at least one mesh),
    // so a whole world arriving at once does not stall a frame.
    std::size_t terrain_shadow_corner_budget = kTerrainShadowCornersPerFrame;
    if (lighting_settings.shadows)
      for (std::size_t index = 0; index < terrain_shadow_sources_.size(); ++index) {
        auto &source = terrain_shadow_sources_[index];
        if (!refresh_terrain_shadow_source(source, index, terrain_shadow_corner_budget))
          continue;
        for (const auto &caster : source.tiles) {
          ModelBuffer *b = model_buffer_or_skip(caster.geometry);
          if (b && !b->uploaded &&
              std::find(model_pending.begin(), model_pending.end(), b) == model_pending.end())
            model_pending.push_back(b);
        }
      }
    // Warmup shares the original immutable upload and completion path.
    // It adds no draw and retains exact geometry identity checks.
    for (const auto &geometry : s.model_warmup) {
      if (!gpu_models() || !geometry)
        throw std::runtime_error("Invalid immutable model warmup");
      ModelBuffer *b = model_buffer_or_skip(*geometry);
      if (b && !b->uploaded &&
          std::find(model_pending.begin(), model_pending.end(), b) == model_pending.end())
        model_pending.push_back(b);
    }
    // Textures: content-hashed cache keyed by guest surface; changed or new
    // ones are uploaded.
    VkDeviceSize texBytes = 0;
    std::vector<TextureUpload> changed;
    std::vector<Tex *> bound(s.textures.size());
    // Slots drawn with white this frame because their texture is waiting for
    // pixels or didn't fit in video memory (#496).
    std::vector<bool> stand_in_slots(s.textures.size());
    std::set<std::uint64_t> requested_texture_pixels;
    for (size_t i = 0; i < s.textures.size(); ++i) {
      const auto &t = s.textures[i];
      const bool has_pixels = (t.format == TexFormat::rgba8888 ? t.pixels32.size()
                                                                : t.pixels.size()) ==
                              size_t(t.width) * t.height;
      const auto awaiting = textures_awaiting_pixels_.find(t.key);
      if (awaiting != textures_awaiting_pixels_.end()) {
        // A mission preload may have uploaded it again in the meantime.
        const bool uploaded_again = current(t.key, t.hash, t.width, t.height);
        const auto retry = texture_retry_at_.find(t.key);
        const bool backing_off = retry != texture_retry_at_.end() && render_frame_ < retry->second;
        if ((!has_pixels || backing_off) && !uploaded_again) {
          // #496: a discarded or queued scene can leave the frontend with a
          // stale receipt. Ask again once the texture can be uploaded.
          if (!backing_off) {
            if (retry != texture_retry_at_.end())
              texture_retry_at_.erase(retry);
            if (requested_texture_pixels.insert(t.key).second)
              mark_texture_awaiting_pixels(t.key);
          }
          bound[i] = &white;
          stand_in_slots[i] = true;
          ++memory_pressure.texture_substitutions;
          continue;
        }
        if (retry != texture_retry_at_.end())
          texture_retry_at_.erase(retry);
        textures_awaiting_pixels_.erase(awaiting);
      }
      auto &c = textures[t.key];
      c.last_used_frame = render_frame_;
      const bool needs_upload = !c.image || c.width != t.width ||
                                c.height != t.height || c.hash != t.hash ||
                                !c.valid;
      mw34::timing::ScopedDuration texture_allocation_timer(
          needs_upload ? gpu_resource_timing_.texture_upload_target()
                       : nullptr);
      // #518: during play an image never narrows, and a 16-bit image whose new
      // content comes in another format, or none, becomes RGBA8.
      mw34::texture_staging::Pack16Choice storage{c.pack, false};
      if (needs_upload && has_pixels)
        storage = choose_storage(mw34::texture_staging::Pack16Rule::keep_or_widen, &c, t);
      if (c.image && (c.width != t.width || c.height != t.height || storage.recreate))
        destroy(c);
      if (!c.image && !create_play_texture(c, t, storage.pack)) {
        ++memory_pressure.texture_substitutions;
        // create_play_texture erased c; draw white until the pixels come back.
        bound[i] = &white;
        stand_in_slots[i] = true;
        continue;
      }
      if (c.hash != t.hash || !c.valid) {
        if (!has_pixels)
          throw std::runtime_error(
              "Vulkan scene renderer: changed texture without pixels");
        if (bridge_config.parallax_materials) {
          c.source_rgb565_hash = c.source_rgba8_hash = 0;
          if (t.format == TexFormat::rgba8888) {
            const auto *pixels = reinterpret_cast<const unsigned char *>(t.pixels32.data());
            c.source_rgb565_hash =
                mw34::materials::canonical_upload_key(t.width, t.height, pixels, 1).hash;
            c.source_rgba8_hash =
                mw34::materials::normal_hash(pixels, t.pixels32.size() * 4);
          } else if (t.format == TexFormat::rgb565) {
            c.source_rgb565_hash =
                mw34::materials::normal_hash(t.pixels.data(), t.pixels.size() * 2);
          }
        }
        // A key the frontend reuses for another kind of texture keeps its image.
        c.source = t.source;
        const VkDeviceSize bytes = mw34::texture_staging::staged_bytes(t.width, t.height, c.pack);
        changed.push_back({&c, &t, c.pack, texBytes});
        texBytes += bytes;
      }
      bound[i] = &c;
    }
    drop_height_on_stand_ins(s, stand_in_slots);
    std::vector<HeightUpload> pending_heights;
    const auto draw_heights = prepare_height_images(s, bound, pending_heights);
    {
      mw34::timing::ScopedDuration texture_staging_timer(
          !changed.empty() ? gpu_resource_timing_.texture_upload_target()
                           : nullptr);
      ensure(texUpload, std::max<VkDeviceSize>(texBytes, 4),
             VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
      auto *staging = static_cast<unsigned char *>(texUpload.mapped);
      for (const auto &upload : changed) {
        const auto &t = *upload.ref;
        if (t.format == TexFormat::rgba8888)
          mw34::texture_staging::stage_rgba8(staging + upload.offset, t.pixels32.data(),
                                             t.pixels32.size(), upload.pack);
        else
          stage_16bit(staging + upload.offset, t);
      }
    }
    ShadowFrame localShadowFrame;
    const ShadowFrame *shadowFrame = &localShadowFrame;
    mw34::effects::Uniform localFixtureLights{};
    const mw34::effects::Uniform *fixtureLights = &localFixtureLights;
    if (!recording_backdrop) {
      localShadowFrame = prepare_shadow(s, environment);
      localFixtureLights = prepare_fixture_shadows(s, bound, s.textures, s.vertices);
    }
    // Upload memory can be write-combined: never read it for CPU comparisons.
    mw34::submission::ExactUniformRuns<mw34::sun::Uniform> uniformRuns;
    std::vector<unsigned> sunUniformIds(s.draws.size());
    std::vector<mw34::tiled::View> tiledFrameViews;
    constexpr unsigned allEffectLights = ~0u - 1;
    std::vector<unsigned> tiledDrawViews(s.draws.size(), ~0u);
    // Palettes are fenced with this scene's other host-coherent uniforms.
    // Per-corner indices live after the immutable geometry vertices.
    std::vector<mw34::skinning::Bone> skin_bones(1);
    std::vector<std::uint32_t> skin_offsets(s.draws.size());
    for (std::size_t at = 0; at < s.draws.size(); ++at) {
      const auto &draw = s.draws[at];
      // A model left out under video memory pressure is not drawn this frame,
      // so its palette would be uploaded and never read.
      if (!draw.model || !draw.model->skin || model_skipped_this_frame(draw))
        continue;
      const auto &bones = draw.model->skin->current;
      if (bones.empty() || bones.size() > 256 || skin_bones.size() > UINT32_MAX - bones.size())
        throw std::runtime_error("Prepared palette size mismatch");
      if (draw.model->geometry->bone_indices.size() != draw.model->geometry->vertices.size())
        throw std::runtime_error("Prepared palette index count mismatch");
      for (const auto index : draw.model->geometry->bone_indices)
        if (index >= bones.size())
          throw std::runtime_error("Prepared palette index out of range");
      skin_offsets[at] = std::uint32_t(skin_bones.size());
      skin_bones.insert(skin_bones.end(), bones.begin(), bones.end());
    }
    const auto skin_bytes = skin_bones.size() * sizeof(mw34::skinning::Bone);
    if (skinRange && skin_bytes > skinRange)
      throw std::runtime_error("Prepared palettes exceed the GPU storage range");
    ensure(skinBuffer, skin_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    std::memcpy(skinBuffer.mapped, skin_bones.data(),
                skin_bones.size() * sizeof(mw34::skinning::Bone));
    frame_skin_bones_ = skin_bones.size();
    bool sunScene = false;
    if (lighting_settings.enabled) {
      if (s.draws.size() > 0xffffffffULL / sunStride)
        throw std::runtime_error(
            "Sun uniform offsets exceed the Vulkan dynamic-offset range");
      ensure(sunBuffer,
             std::max<VkDeviceSize>(sunStride, sunStride * s.draws.size()),
             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
      ensure(effectBuffer, sizeof(mw34::effects::Uniform),
             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
      const mw34::effects::Uniform noEffects{};
      const auto &fx = s.hud || s.frontend_canvas ? noEffects : *fixtureLights;
      std::memcpy(effectBuffer.mapped, &fx, sizeof(fx));
      mw34::tiled::validate_lights(fx);
      if (effects_settings.enabled && fx.params[0] > 0) {
        init_tiled();
        mw34::tiled::ViewBudget budget{tiledRange, tiledListAlignment};
        float wrap_rounding = 0;
        for (const auto &draw : s.draws)
          wrap_rounding = std::max(
              wrap_rounding, mw34::tiled::wrap_rounding(draw.producer_view.wrap_offset));
        for (size_t at = 0; at < s.draws.size(); ++at) {
          const auto &d = s.draws[at];
          if (s.hud || s.frontend_canvas || d.sky || !sun_lit(d))
            continue;
          mw34::tiled::Mat34 camera{};
          const auto report_affine_fallback = [&](const char *reason) {
            const auto &matrix = d.model ? d.model->sun_world : d.sun_tl->camera_world;
            const auto matrix_scale = [&](unsigned row) {
              const double x = matrix[row * 4], y = matrix[row * 4 + 1],
                           z = matrix[row * 4 + 2];
              return std::sqrt(x * x + y * y + z * z);
            };
            // One log line is built from pieces, so it goes out in a single MW3_LOG call.
            char number[48];
            const std::string model_id =
                d.model ? std::to_string(static_cast<unsigned long long>(d.model->geometry->key))
                        : std::string("none");
            std::string matrix_text;
            for (unsigned element = 0; element < matrix.size(); ++element) {
              std::snprintf(number, sizeof number, "%s%.6g", element ? "," : "", matrix[element]);
              matrix_text += number;
            }
            if (d.model) {
              matrix_text += "] camera=[";
              for (unsigned element = 0; element < d.model->camera.size(); ++element) {
                std::snprintf(number, sizeof number, "%s%.6g", element ? "," : "",
                              d.model->camera[element]);
                matrix_text += number;
              }
            }
            MW3_LOG(W,
                    "Tiled lights: affine all-light fallback draw=%zu source=%s "
                    "model_id=%s model_name=unavailable scale=(%.6g,%.6g,%.6g) "
                    "translation=(%.6g,%.6g,%.6g) matrix=[%s] reason=%s\n",
                    at, d.model ? "model" : "TL", model_id.c_str(), matrix_scale(0),
                    matrix_scale(1), matrix_scale(2), matrix[3], matrix[7], matrix[11],
                    matrix_text.c_str(), reason);
          };
          if (!mw34::tiled::try_affine_camera_or_all_lights(
                  camera, tiledDrawViews[at], allEffectLights, tiledAffineFallbackReported,
                  [&] {
                    if (d.model && d.model->has_world_to_camera &&
                        mw34::tiled::matches_model_camera(d.model->world_to_camera,
                                                         d.model->sun_world, d.model->camera))
                      return d.model->world_to_camera;
                    return d.model
                               ? mw34::tiled::compose_affine(
                                     d.model->camera,
                                     mw34::tiled::inverse_affine(d.model->sun_world))
                               : mw34::tiled::inverse_affine(d.sun_tl->camera_world);
                  },
                  report_affine_fallback))
            continue;
          camera = mw34::tiled::without_wrap(camera, d.producer_view.wrap_offset);
          const auto &projection = d.model ? d.model->projection : d.sun_tl->projection;
          // Malformed per-draw projection: draw without local effect lights, bounded
          // warning, never end the game. ~0u is the index every unlit draw uses.
          mw34::tiled::View v{};
          if (!mw34::tiled::try_draw_view_or_no_effect_lights(
                  v, tiledDrawViews[at], ~0u, tiledProjectionFallbackReported,
                  camera, projection, width, height, rw, rh))
            continue;
          v.depth[2] = wrap_rounding;
          auto found =
              std::find_if(tiledFrameViews.begin(), tiledFrameViews.end(), [&](const auto &prior) {
                return mw34::tiled::same_view(prior, v);
              });
          if (found != tiledFrameViews.end()) {
            tiledDrawViews[at] = unsigned(found - tiledFrameViews.begin());
          } else if (budget.reserve(mw34::tiled::bytes(v))) {
            tiledDrawViews[at] = unsigned(tiledFrameViews.size());
            tiledFrameViews.push_back(v);
          } else {
            // Preserve this exact draw's lighting when the tiled optimization is full.
            tiledDrawViews[at] = allEffectLights;
            if (!tiledOverflowReported) {
              MW3_LOG(W, "Tiled lights: GPU all-light overflow path; "
                                   "views=%zu bytes=%llu range=%llu\n",
                           budget.views, static_cast<unsigned long long>(budget.used),
                           static_cast<unsigned long long>(budget.range));
              tiledOverflowReported = true;
            }
          }
        }
      }
      prepare_tiled(tiledFrameViews);
      tiled_views_last = tiledFrameViews.size();
      tiled_all_light_draws_last = 0;
      tiled_draw_modes_last.assign(s.draws.size(), 0);
      effect_light_peak =
          std::max(effect_light_peak, std::uint64_t(fx.params[0]));
      fixture_light_peak =
          std::max(fixture_light_peak, std::uint64_t(fx.params[2]));
      effect_light_peak =
          std::max(effect_light_peak, std::uint64_t(fx.params[0]));
      fixture_light_peak =
          std::max(fixture_light_peak, std::uint64_t(fx.params[2]));
      // The sun is the same for every draw; each draw adds its own matrices below.
      const mw34::sun::Uniform scene_sun = mw34::sun::uniform({}, environment);
      for (size_t at = 0; at < s.draws.size(); ++at)
        if (!s.hud && sun_lit(s.draws[at])) {
          const auto &draw = s.draws[at];
          mw34::sun::Uniform u;
          if (draw.model) {
            const auto &instance = *draw.model;
            const auto &geometry = *instance.geometry;
            auto previous = sunChecked.find(geometry.key);
            if (previous == sunChecked.end() ||
                previous->second != geometry.hash) {
              for (const auto &v : geometry.vertices) {
                const double n = double(v.nx) * v.nx + double(v.ny) * v.ny +
                                 double(v.nz) * v.nz;
                if (!std::isfinite(n) || n < 1e-12)
                  throw std::runtime_error(
                      "Sun prototype has an invalid source normal");
              }
              sunChecked[geometry.key] = geometry.hash;
            }
            u = scene_sun;
            u.normal = instance.sun_normal;
            u.projection = {instance.projection[1], instance.projection[2],
                            instance.projection[3], instance.projection[4]};
            u.extra[0] = instance.projection[0];
            u.world = instance.sun_world;
            u.geometry_fog0 = instance.geometry_fog0;
            u.geometry_fog1 = instance.geometry_fog1;
            u.extra[1] = uses_mech_normals(draw) ? environment.normal_strength
                                                 : environment.ground_normal_strength;
          } else {
            const auto &light = *draw.sun_tl;
            u = scene_sun;
            u.normal = light.camera_world;
            u.projection = {light.projection[1], light.projection[2],
                            light.projection[3], light.projection[4]};
            const float tl_normal_strength = uses_mech_normals(draw)
                                                 ? environment.normal_strength
                                                 : environment.ground_normal_strength;
            u.extra = {light.projection[0], tl_normal_strength,
                       environment.shadow_debug ? 1.f : 0.f, 1};
          }
          if (draw.geometry_debug_normals)
            u.ambient[3] = 1;
          if (environment.normals && draw.surface_parameters[3] > .5f &&
              draw.surface_eye[3] > .5f && !draw.sky && !draw.key.blend &&
              !draw.condition_schematic && !draw.geometry_debug_normals) {
            u.surface_parameters = draw.surface_parameters;
            u.surface_eye = draw.surface_eye;
          }
          // World rain (#997): the wet layer, with how much this surface soaks up.
          if (s.world_wetness > 0.f && !draw.sky && !draw.key.blend) {
            float porosity = uses_mech_normals(draw) ? mw34::world_rain::kMechPorosity
                                                     : mw34::world_rain::kGroundPorosity;
            if (draw.surface_parameters[3] > .5f)
              porosity = mw34::world_rain::material_porosity(draw.surface_parameters[0],
                                                             draw.surface_parameters[2]);
            // w 2 marks a mech, whose surface moves through the world.
            u.wet = {s.world_wetness, porosity, s.world_rain_clock,
                     uses_mech_normals(draw) ? 2.f : 1.f};
          }
          height_uniform(s, draw, draw_heights[at], u);
          if (skyEyeValid) {
            const bool has_own_eye = draw.sun_tl && !draw.sky;
            if (has_own_eye) {
              const auto &eye = draw.sun_tl->camera_world;
              u.sky_eye = {eye[3], eye[7], eye[11], 1};
            } else {
              u.sky_eye = {skyEye[3], skyEye[7], skyEye[11], 1};
              // A repeated map block is seen from the moved camera, as its TL draws are. Sky
              // draws are not: they take their camera from a neighbouring draw.
              if (draw.model)
                for (unsigned axis = 0; axis < 3; ++axis)
                  u.sky_eye[axis] += draw.producer_view.wrap_offset[axis];
            }
          }
          if (draw.sky)
            u.extra[3] = 1.f + float(draw.sky);
          if (const char *dbg = bridge_config.sky_debug.empty()
                                    ? nullptr
                                    : bridge_config.sky_debug.c_str())
            u.sky_blend[3] =
                *dbg == '3'
                    ? 3.f + float(draw.sky     ? 3
                                  : draw.model ? (draw.model->world ? 1 : 2)
                                               : 0)
                : *dbg == '2' ? 2.f
                              : 1.f + float(at % 13) / 13.f;
          if (shadowFrame->active) {
            const auto &sun = environment;
            for (unsigned i = 0; i < 12; ++i)
              u.shadow[i] = float(shadowFrame->view.rows[i]);
            u.shadow_params = {
                1.f, float(shadowFrame->view.texel),
                float(sun.shadow_bias * shadowFrame->view.depth_scale),
                sun.shadow_darkness};
          }
          if (draw.normal_texture < 0)
            u.extra[1] = 0;
          if (draw.normal_texture >= 0 &&
              ((draw.detail_role == 3 && draw.sky == 1) ||
               (draw.detail_role > 0 && draw.detail_role < 3 && !draw.sky &&
                (draw.sun_tl || (draw.model && draw.model->world)))))
            mw34::detail::uniform(u, draw.detail_role, s.detail_settings,
                                  s.detail_time);
          u.detail_motion[3] =
              draw.key.blend ? -1.f : environment.night_world_gain;
          // Tells the shader to work out the normal's blue, which this image lacks (#1008).
          const Tex *normal_map =
              bound_normal_map(draw, bound, stand_in_slots, environment, s.detail_settings);
          u.detail_motion[1] =
              normal_map && normal_map->pack == mw34::texture_staging::Pack16::r8g8_normal ? 1.f
                                                                                          : 0.f;
          s.emissions.apply(draw.emission_index, u);
          const auto &wrap = draw.producer_view.wrap_offset;
          u.wrap_offset = {wrap[0], wrap[1], wrap[2], 0};
          if (tiledDrawViews[at] == allEffectLights) {
            u.tiled_lights = {0, 0, 0, 2};
            ++tiled_all_light_draws_last;
            tiled_draw_modes_last[at] = 2;
          } else if (tiledDrawViews[at] != ~0u) {
            tiled_draw_modes_last[at] = 1;
            const auto id = tiledDrawViews[at];
            u.tiled_lights = {tiledFrameViews[id].extent[2], tiledFrameViews[id].extent[3],
                              tiledOffsets[id], 1};
          }
          if (draw.model && draw.model->skin && !model_skipped_this_frame(draw))
            u.skin = {skin_offsets[at],
                      std::uint32_t(draw.model->geometry->vertices.size() * 8), 1, 0};
          sunUniformIds[at] = uniformRuns.identify(u);
          std::memcpy(static_cast<unsigned char *>(sunBuffer.mapped) +
                          at * sunStride,
                      &u, sizeof(u));
          sunScene = true;
        }
    }
    emission_draw_records += s.draws.size();
    emission_payloads += s.emissions.size();
    const auto canopy_prep = prepare_canopy(s);
    std::array<bool, 2> jittered_roles{};
    if (bridge_config.temporal_inputs && bridge_config.temporal_jitter && temporal_world_open_ &&
        !temporal_frame_poisoned_ && !recording_backdrop && !s.hud && !s.frontend_canvas &&
        !s.guest_surface_write && !target_frontend) {
      jittered_roles = check_temporal_jitter_scene_mix(s, readback_out);
    }
    const bool temporal_world_scene =
        bridge_config.temporal_inputs && temporal_world_open_ && !temporal_frame_poisoned_ &&
        !recording_backdrop && !s.hud && !s.frontend_canvas && !s.guest_surface_write &&
        s.has_depth && !target_frontend;
    bool records_temporal_replay = false;
    if (temporal_world_scene) {
      const auto internal = internal_world_extent();
      if (rw == internal.width && rh == internal.height &&
          temporal_targets_ready(internal.width, internal.height)) {
        reserve_temporal_replay(s);
        records_temporal_replay = true;
      }
    }
    // Descriptor sets: one per distinct (texture, sampler).
    const auto descriptor_count = material_descriptor_capacity(s.draws.size(), fixtureFrameCasters.size());
    if (descriptorCapacity < descriptor_count - 63)
      pool(unsigned(descriptor_count));
    check(f.vkResetDescriptorPool(device, descriptorPool, 0),
          "reset descriptor pool");
    std::array<std::map<std::pair<Tex *, unsigned>, VkDescriptorSet>, 3> material_sets;
    std::vector<VkDescriptorSet> drawSets(s.draws.size());
    std::vector<unsigned> visibility_flags(s.draws.size());
    for (size_t i = 0; i < s.draws.size(); ++i) {
      const auto &d = s.draws[i];
      if (d.texture >= 0 && size_t(d.texture) >= bound.size())
        throw std::runtime_error(
            "Scene albedo texture slot out of range: draw=" +
            std::to_string(i) + " slot=" + std::to_string(d.texture) +
            " textures=" + std::to_string(bound.size()));
      Tex *t = d.canopy_glass && canopy_field_tex_.view
                   ? &canopy_field_tex_
                   : (d.texture >= 0 ? bound[size_t(d.texture)] : &white);
      const unsigned backdrop = range_backdrop(s, d);
      if (backdrop) visibility_flags[i] = (1U << 15) | (range_backdrops()[backdrop-1].resident ? (1U << 14) : 0U);
      auto &sets = material_sets[backdrop];
      auto it = sets.find({t, d.sampler});
      if (it == sets.end()) {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = descriptorPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout;
        VkDescriptorSet set{};
        check(f.vkAllocateDescriptorSets(device, &ai, &set), "descriptor set");
        VkDescriptorImageInfo info{sampler(d.sampler), t->view,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = set;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &info;
        f.vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
        VkDescriptorImageInfo sky{sampler(3U | (3U << 4) | (3U << 8)),
            backdrop ? range_backdrops()[backdrop - 1].color.view : white.view,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        w.dstBinding = 2;
        w.pImageInfo = &sky;
        f.vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
        it = sets.emplace(std::make_pair(t, d.sampler), set).first;
      }
      drawSets[i] = it->second;
    }
    if (!recording_backdrop) fixture_shadow_sets(material_sets[0]);
    std::map<MaterialDescriptorKey, VkDescriptorSet> normalSets;
    std::vector<VkDescriptorSet> drawNormalSets(s.draws.size());
    if (lighting_settings.enabled) {
      for (size_t i = 0; i < s.draws.size(); ++i) {
        const auto &d = s.draws[i];
        if (normal_map_active(d, environment, s.detail_settings) && d.normal_texture >= 0 &&
            size_t(d.normal_texture) >= bound.size())
          throw std::runtime_error(
              "Scene normal texture slot out of range: draw=" +
              std::to_string(i) + " slot=" + std::to_string(d.normal_texture) +
              " textures=" + std::to_string(bound.size()));
        Tex *normal_map =
            bound_normal_map(d, bound, stand_in_slots, environment, s.detail_settings);
        Tex *t = normal_map ? normal_map : &flatNormal;
        const unsigned normal_sampler =
            d.detail_role > 0 && d.detail_role < 3 ? 0x10113U : d.sampler;
        // A normal texture's cache hash is its immutable upload version. Height
        // adds its full pack owner, source digests, image/version and sampler.
        MaterialDescriptorKey material_key{};
        material_key.normal_width = t->width;
        material_key.normal_height = t->height;
        material_key.normal_sampler = normal_sampler;
        if (t != &flatNormal) {
          const auto &normal_ref = s.textures[std::size_t(d.normal_texture)];
          material_key.normal_key = normal_ref.key;
          material_key.normal_version = normal_ref.hash;
        }
        Tex *height_texture = &white;
        // Height sampling has fixed linear, clamp, level-zero policy. Declared
        // wrap/mirror/clamp and atlas selection are applied in the shader.
        material_key.height_sampler = 3U | (3U << 4) | (3U << 8);
        if (draw_heights[i]) {
          material_key.height = height_key(*d.height_binding);
          material_key.normal_source_hash = d.height_binding->normal_hash;
          height_texture = &draw_heights[i]->texture;
        }
        auto it = normalSets.find(material_key);
        if (it == normalSets.end()) {
          VkDescriptorSetAllocateInfo ai{};
          ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
          ai.descriptorPool = descriptorPool;
          ai.descriptorSetCount = 1;
          ai.pSetLayouts = &normalSetLayout;
          VkDescriptorSet set{};
          check(f.vkAllocateDescriptorSets(device, &ai, &set),
                "normal descriptor set");
          VkDescriptorImageInfo info{sampler(normal_sampler), t->view,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
          VkWriteDescriptorSet w{};
          w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          w.dstSet = set;
          w.descriptorCount = 1;
          w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
          w.pImageInfo = &info;
          f.vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
          VkDescriptorImageInfo height_info{sampler(material_key.height_sampler),
                                             height_texture->view,
                                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
          w.dstBinding = 1;
          w.pImageInfo = &height_info;
          f.vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
          it = normalSets.emplace(std::move(material_key), set).first;
        }
        drawNormalSets[i] = it->second;
      }
    }
    VkDescriptorSet sunSet{};
    std::vector<VkDescriptorSet> skin_sets(s.draws.size());
    if (sunScene) {
      VkDescriptorSetAllocateInfo ai{};
      ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      ai.descriptorPool = descriptorPool;
      ai.descriptorSetCount = 1;
      ai.pSetLayouts = &sunSetLayout;
      check(f.vkAllocateDescriptorSets(device, &ai, &sunSet),
            "sun descriptor set");
      VkDescriptorBufferInfo info{sunBuffer.buffer, 0,
                                  sizeof(mw34::sun::Uniform)};
      VkDescriptorImageInfo shadowInfo{
          shadowSampler, shadowView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      VkDescriptorBufferInfo effectInfo{effectBuffer.buffer, 0,
                                        sizeof(mw34::effects::Uniform)};
      std::array<VkWriteDescriptorSet, 8> w{};
      for (auto &x : w) {
        x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        x.dstSet = sunSet;
        x.descriptorCount = 1;
      }
      w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
      w[0].pBufferInfo = &info;
      w[1].dstBinding = 1;
      w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w[1].pImageInfo = &shadowInfo;
      w[2].dstBinding = 2;
      w[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      w[2].pBufferInfo = &effectInfo;
      VkDescriptorImageInfo fixtureInfo{
          fixtureShadowSampler, fixtureShadowView,
          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      w[3].dstBinding = 3;
      w[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w[3].pImageInfo = &fixtureInfo;
      VkDescriptorBufferInfo tileInfo{tiledLists.buffer, 0, tiledLists.size};
      w[4].dstBinding = 4;
      w[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[4].pBufferInfo = &tileInfo;
      if (!softDepthImage.view)
        throw std::runtime_error("Soft sprite edges: lit scene without its depth copy");
      VkDescriptorImageInfo softDepthInfo{sampler((3U << 4) | (3U << 8)), softDepthImage.view,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      w[5].dstBinding = 5;
      w[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      w[5].pImageInfo = &softDepthInfo;
      VkDescriptorBufferInfo skinInfo{skinBuffer.buffer, 0, skinBuffer.size};
      // Non-skinned draws also need a fully bound default set.
      w[6].dstBinding = 6;
      w[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[6].pBufferInfo = &skinInfo;
      w[7].dstBinding = 7;
      w[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[7].pBufferInfo = &skinInfo;
      f.vkUpdateDescriptorSets(device, unsigned(w.size()), w.data(), 0, nullptr);
      for (std::size_t at = 0; at < s.draws.size(); ++at) {
        const auto &draw = s.draws[at];
        if (!draw.model || !draw.model->skin || model_skipped_this_frame(draw))
          continue;
        check(f.vkAllocateDescriptorSets(device, &ai, &skin_sets[at]), "skin descriptor set");
        for (auto &write : w)
          write.dstSet = skin_sets[at];
        const auto &buffer = model_buffers.at(draw.model->geometry->key).local;
        VkDescriptorBufferInfo geometryInfo{buffer.buffer, 0, buffer.size};
        w[6].pBufferInfo = &geometryInfo;
        f.vkUpdateDescriptorSets(device, unsigned(w.size()), w.data(), 0, nullptr);
      }
    }
    ++native_alpha_scenes_;
    prepare_native_alpha_batch(s);
    prepare_native_alpha_queries(native_alpha_scene_draws_);
    // The replay reads what was prepared above and writes only temporal state, so it can be
    // recorded beside the picture. The variables it refers to outlive `replay_joined`.
    const RecordingHelper::Joined replay_joined(temporal_replay_helper_);
    if (records_temporal_replay) {
      // Both threads ask for the jitter; with it chosen here, they only read it.
      if (!readback_out) {
        for (unsigned role = 0; role < 2; ++role)
          if (jittered_roles[role])
            latch_temporal_jitter_for_role(role);
      }
      temporal_replay_helper_.start([&] {
        record_temporal_replay(s, skin_offsets, drawSets, skin_sets, sunSet, visibility_flags,
                               readback_out);
      });
    }
    trace::VkFrameTrace::ScopedRecord scene_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::Scene);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin");
    scene_trace.on_cmd_began(cmd);
    record_wait_for_earlier_scenes();
    begin_native_alpha_queries();
    record_native_alpha_batch(s);
    stamp_native_alpha_query();
    record_height_uploads(pending_heights);
    record_tiled(tiledFrameViews);
    record_canopy(s, canopy_prep);
    if (profile_queries) {
      f.vkCmdResetQueryPool(cmd, profile_queries, 0, 2);
      f.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            profile_queries, 0);
    }
    // Static model geometry reaches device-local memory once. Subsequent
    // frames send only controller matrices and projection constants.
    for (auto *b : model_pending) {
      VkBufferCopy c{0, 0, b->local.size};
      f.vkCmdCopyBuffer(cmd, b->staging.buffer, b->local.buffer, 1, &c);
      if (b->indices.buffer) {
        VkBufferCopy indices{0, 0, b->indices.size};
        f.vkCmdCopyBuffer(cmd, b->index_staging.buffer, b->indices.buffer, 1,
                          &indices);
      }
      b->uploaded = true;
      ++model_uploads;
      model_uploaded_bytes += c.size;
    }
    if (!model_pending.empty()) {
      VkMemoryBarrier mb{};
      mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask =
          VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
          VK_ACCESS_SHADER_READ_BIT;
      f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                                 VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    {
      mw34::timing::ScopedDuration texture_record_timer(
          !changed.empty() ? gpu_resource_timing_.texture_upload_target()
                           : nullptr);
      for (const auto &upload : changed) {
        Tex *c = upload.tex;
        const TextureRef *t = upload.ref;
        barrier(c->image,
                c->valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                         : VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                c->valid ? VK_ACCESS_SHADER_READ_BIT : 0,
                VK_ACCESS_TRANSFER_WRITE_BIT,
                c->valid ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                         : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 0,
                c->levels);
        copyIn(texUpload.buffer, upload.offset, c->image, t->width, t->height,
               VK_IMAGE_ASPECT_COLOR_BIT);
        generate_mips(*c);
        c->hash = t->hash;
        c->valid = true;
        ++uploads;
      }
    }
    if (recording_backdrop) {
      // An earlier scene may still be reading these images. Starting from the stages that
      // write them, not from the top of the pipe, keeps their new contents behind the wait
      // that record_wait_for_earlier_scenes() recorded.
      barrier(recording_backdrop->color.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              0,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(range_backdrop_sets[range_backdrop_set].depth.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              0,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
    } else if (!upload_in) {
      // Keep the resident content: from the layout the previous scene left
      // (attachment, or transfer source after a copy-out).
      const bool att = in_attachment_layout;
      auto color_layout = att ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                              : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      auto depth_layout = att ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                              : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      VkAccessFlags color_access = att ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                      : VK_ACCESS_TRANSFER_READ_BIT;
      VkAccessFlags depth_access = att ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                                      : VK_ACCESS_TRANSFER_READ_BIT;
      // Discard only fully replaced contents or the fresh output pair, which
      // has no previous contents even without a leading full clear.
      if ((leading_full_clear(s) & 3) == 3 ||
          (output_images_undefined && !reduced_world_active)) {
        color_layout = depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;
        color_access = depth_access = 0;
      }
      barrier(colorImage.image,
              color_layout,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              color_access,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              att ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                  : VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image,
              depth_layout,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              depth_access,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              att ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                  : VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
    } else {
      barrier(colorImage.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
      copy_in_scaled(depthOffset);
      barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    in_attachment_layout = true;
    // Apply world AA before the first HUD pass so text and overlays stay sharp.
    const bool defer_reduced_world_fxaa =
        worldColor.image &&
        reduced_world_phase_ == ReducedWorldPhase::world;
    // Guest writes need AA before adding full-resolution UI to a promoted
    // reduced world (a5cdd3428). After a discard, leave AA pending just as at
    // 100%: a guest write must not filter the abandoned picture. Selecting a
    // new reduced world restores the guest-write boundary for live work.
    if (gameplay_phase_ == GameplayPhase::implicit && !defer_reduced_world_fxaa &&
        (s.hud || (s.guest_surface_write && worldColor.image && !discarded_reduced_world)) &&
        quality_world_dirty && fxaa_enabled()) {
      scene_trace.on_inline_quality_begin(cmd);
      record_fxaa();
      scene_trace.on_inline_quality_end(cmd);
    }
    if (!recording_backdrop) {
      if (shadowFrame->active && !shadowFrame->reused)
        record_shadow(*shadowFrame);
      record_fixture_shadows(*fixtureLights);
    }
    // Unlit draws always have the soft-edge depth copy bound, so it must be in
    // a readable layout even before its first copy (#892).
    if (softDepthImage.image && softDepthLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
      barrier(softDepthImage.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, VK_ACCESS_SHADER_READ_BIT,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
      softDepthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    // The same for the scene colour copy (#997), bound beside it.
    if (sceneColorImage.image && sceneColorLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
      barrier(sceneColorImage.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, VK_ACCESS_SHADER_READ_BIT,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      sceneColorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    if (effectsColorImage.image && effectsColorLayout == VK_IMAGE_LAYOUT_UNDEFINED) {
      barrier(effectsColorImage.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, VK_ACCESS_SHADER_READ_BIT,
              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      effectsColorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }
    VkRenderPassBeginInfo rb{};
    rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass = renderPass;
    rb.framebuffer = recording_backdrop ? recording_backdrop->framebuffer : framebuffer;
    rb.renderArea = {{0, 0}, {rw, rh}};
    f.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0, 0, float(rw), float(rh), 0, 1};
    f.vkCmdSetViewport(cmd, 0, 1, &vp);
    VkDeviceSize zero = 0;
    f.vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer.buffer, &zero);
    VkBuffer boundVertices = vertexBuffer.buffer;
    // Soft sprite edges (#892): only the ordinary full-resolution world pass
    // has a depth copy that matches what it draws.
    const bool soft_edges_possible = softDepthSet && !recording_backdrop &&
        s.has_depth && !s.hud &&
        !s.frontend_canvas && !s.guest_surface_write;
    bool soft_depth_current = false; // the copy holds every depth written so far
    unsigned soft_depth_copies = 0;
    const auto copy_soft_depth = [&] {
      f.vkCmdEndRenderPass(cmd);
      // Depth is written at both fragment test stages (early tests for opaque
      // draws), so both must be finished before the copy reads it.
      barrier(depthImage.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
      barrier(softDepthImage.image, softDepthLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
      VkImageCopy region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
      region.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
      region.extent = {rw, rh, 1};
      f.vkCmdCopyImage(cmd, depthImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       softDepthImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      barrier(depthImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
      barrier(softDepthImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
      softDepthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      // renderPass declares no subpass dependencies, so nothing orders the
      // colour written before the split against the resumed pass loading and
      // blending over it. Order it here, as the other split passes do.
      barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      // The render pass loads its attachments, so the picture carries on.
      f.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
      f.vkCmdSetViewport(cmd, 0, 1, &vp);
      soft_depth_current = true;
      ++soft_depth_copies;
      ++soft_depth_copy_count;
    };
    // Ours (#997): the scene's colour so far, for the world rain's cockpit
    // glass to refract and for saving the displayed scene around the isolated
    // effects reflection replay (#1074).
    bool scene_color_copied = false;
    const auto sync_depth_across_split = [&] {
      // renderPass declares no subpass dependencies, so order depth writes
      // before a split against depth reads/writes in the resumed pass.
      barrier(depthImage.image, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT);
    };
    // wet_near: the near plane when the copy is for the wet pass, else 0.
    const auto copy_color_into = [&](Image &target, VkImageLayout &layout, float wet_near) {
      f.vkCmdEndRenderPass(cmd);
      barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(target.image, layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      VkImageCopy region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.extent = {rw, rh, 1};
      f.vkCmdCopyImage(cmd, colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      if (wet_near > 0.0f)
        record_wet_prepare(wet_near, nullptr);
      sync_depth_across_split();
      f.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
      f.vkCmdSetViewport(cmd, 0, 1, &vp);
    };
    const auto copy_scene_color = [&](float wet_near = 0.0f) {
      copy_color_into(sceneColorImage, sceneColorLayout, wet_near);
      scene_color_copied = true;
      ++scene_color_copy_count;
    };
    // Ours (#1074): isolated wet effects reflection source collection.
    // Armed after the main-world wet base pass and consumed (or skipped when
    // empty) at the effects reflection pass, never crossing clears or views.
    struct EffectsReflectionDraw {
      unsigned draw_index;
      unsigned vertex_count;
      TlPush push;
      mw34::world_rain::EffectsReflectionSource source;
    };
    mw34::world_rain::EffectsReflectionGate effects_reflection_gate{};
    std::vector<EffectsReflectionDraw> effects_reflection_draws;
    const auto build_effects_reflection_mask = [&](const ::platform::ProducerView &pass_view) {
      // Save the actual current displayed scene into sceneColorImage, clear
      // only the colour attachment to transparent black, replay the collected
      // eligible TL sprites depth-tested without depth writes or blending,
      // capture that isolated RGBA mask into effectsColorImage, then restore
      // the exact original scene from sceneColorImage before resuming.
      copy_scene_color();
      VkClearAttachment clear_color{};
      clear_color.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      clear_color.colorAttachment = 0;
      clear_color.clearValue.color = {{0.0f, 0.0f, 0.0f, 0.0f}};
      VkClearRect clear_rect{{{0, 0}, {rw, rh}}, 0, 1};
      f.vkCmdClearAttachments(cmd, 1, &clear_color, 1, &clear_rect);

      f.vkCmdBindVertexBuffers(cmd, 2, 1, &fogBuffer.buffer, &zero);
      if (boundVertices != vertexBuffer.buffer) {
        f.vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer.buffer, &zero);
        boundVertices = vertexBuffer.buffer;
      }
      bind_soft_edge_set();
      const float fallback_near =
          (pass_view.projection.near_z > 0.0f && std::isfinite(pass_view.projection.near_z))
              ? pass_view.projection.near_z
              : 0.0f;
      WetLightTiles light_tiles{int(rw), int(rh)};
      for (const auto &item : effects_reflection_draws) {
        const auto &src_draw = s.draws[item.draw_index];
        mark_wet_light(light_tiles, s, src_draw.first, item.vertex_count, item.push.base);
        // Only re-set the viewport under jitter, so the default command stream
        // stays exactly as it is on develop.
        if (bridge_config.temporal_jitter) {
          const auto jitter = temporal_jitter_for_draw(s, src_draw, readback_out);
          const VkViewport replay_viewport{jitter[0], jitter[1], float(rw), float(rh), 0, 1};
          f.vkCmdSetViewport(cmd, 0, 1, &replay_viewport);
        }
        PipelineKey replay_key = src_draw.key;
        replay_key.blend = 0;
        replay_key.zwrite = 0;
        const VkPipeline replay_pipeline =
            pipeline(replay_key, false, false, false, false,
                     (src_draw.push.mode[3] & 0x80000000U) != 0);
        f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, replay_pipeline);
        f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0,
                                  1, &drawSets[item.draw_index], 0, nullptr);
        const VkRect2D sc = scaled(src_draw.scissor);
        f.vkCmdSetScissor(cmd, 0, 1, &sc);
        TlPush replay_push = item.push;
        replay_push.soft_edge[3] =
            item.source == mw34::world_rain::EffectsReflectionSource::Fire ? -2.0f : -1.0f;
        if (!(replay_push.soft_edge[0] > 0.0f && std::isfinite(replay_push.soft_edge[0]))) {
          const float draw_near = src_draw.producer_view.projection.near_z;
          replay_push.soft_edge[0] =
              (draw_near > 0.0f && std::isfinite(draw_near)) ? draw_near : fallback_near;
        }
        const bool is_additive = src_draw.key.src == 2 && src_draw.key.dst == 2;
        replay_push.wet_camera1[0] = is_additive ? 1.0f : 0.0f;
        f.vkCmdPushConstants(cmd, pipelineLayout,
                             VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                             0, sizeof(replay_push), &replay_push);
        f.vkCmdDraw(cmd, item.vertex_count, 1, src_draw.first, 0);
      }

      f.vkCmdEndRenderPass(cmd);
      // Capture isolated RGBA mask from colorImage into effectsColorImage.
      barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(effectsColorImage.image, effectsColorLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      VkImageCopy region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.extent = {rw, rh, 1};
      f.vkCmdCopyImage(cmd, colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       effectsColorImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      barrier(effectsColorImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      effectsColorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      record_wet_prepare(fallback_near, &light_tiles);

      // Restore the exact original scene from sceneColorImage back into colorImage.
      barrier(sceneColorImage.image, sceneColorLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      f.vkCmdCopyImage(cmd, sceneColorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      barrier(sceneColorImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      sceneColorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      barrier(colorImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_IMAGE_ASPECT_COLOR_BIT);
      sync_depth_across_split();
      f.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
      f.vkCmdSetViewport(cmd, 0, 1, &vp);
    };
    const bool capture_flare_sky = flare_sky_requested_ && !recording_backdrop &&
        rgba && s.has_depth &&
        !s.hud && !s.frontend_canvas && !s.guest_surface_write && !s.pom_diagnostic_mode;
    std::vector<FlareSkyDraw> flare_sky_draws;
    std::uint64_t flare_sky_generation = 0;
    // Coalesce only adjacent complete TL triangle lists. All effective
    // GPU inputs must match bit-for-bit; never cross clears or model draws.
    // The shaders use vertex attributes, not primitive/draw IDs.
    const bool combine = bridge_config.tl_combine;
    auto same_tl = [&](unsigned a, unsigned b) {
      const auto &left = s.draws[a];
      const auto &right = s.draws[b];
      if (left.model || right.model || left.native_alpha || right.native_alpha || left.screen_2d ||
          right.screen_2d || left.key.points || right.key.points || !left.count || !right.count ||
          left.count % 3 || right.count % 3 || left.key.packed() != right.key.packed() ||
          left.native_sky != right.native_sky || left.sky != right.sky ||
          left.depth_only != right.depth_only || left.canopy_glass != right.canopy_glass ||
          left.scene_color != right.scene_color ||
          (bridge_config.temporal_inputs && (left.static_scenery != right.static_scenery ||
                                             left.main_camera_pass != right.main_camera_pass)) ||
          left.effects_reflection_source != right.effects_reflection_source ||
          !::platform::same_producer_view_bits(left.producer_view, right.producer_view) ||
          drawSets[a] != drawSets[b] ||
          !mw34::materials::same_height_binding(left.height_binding, right.height_binding) ||
          std::memcmp(&left.push, &right.push, sizeof(Push)) != 0 ||
          std::memcmp(&left.scissor, &right.scissor, sizeof(VkRect2D)) != 0)
          return false;
      const bool lit = !s.hud && sun_lit(left);
      if (lit != (!s.hud && sun_lit(right)))
        return false;
      if (lit && (drawNormalSets[a] != drawNormalSets[b] ||
                  sunUniformIds[a] != sunUniformIds[b]))
        return false;
      return true;
    };
    // Draw and clear indices refer to separate arrays, but their ordering is
    // shared.
    std::array<float, 2> current_vp_jitter{0.f, 0.f};
    const bool alpha_profiling_enabled = cc::geometry::alpha::profile::enabled();
    for (size_t orderAt = 0; orderAt < s.order.size(); ++orderAt) {
      const auto &o = s.order[orderAt];
      if (o.clear) {
        effects_reflection_gate.on_clear();
        effects_reflection_draws.clear();
        const auto &c = s.clears[o.index];
        std::vector<VkClearAttachment> at;
        if (c.flags & 1) {
          VkClearAttachment a{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
          std::memcpy(a.clearValue.color.float32, c.color, 16);
          at.push_back(a);
        }
        if ((c.flags & 2) && s.has_depth) {
          soft_depth_current = false;
          VkClearAttachment a{VK_IMAGE_ASPECT_DEPTH_BIT, 0, {}};
          a.clearValue.depthStencil.depth = c.z;
          at.push_back(a);
        }
        std::vector<VkClearRect> rects;
        for (const auto &r : c.rects)
          rects.push_back({scaled(r), 0, 1});
        if (!at.empty() && !rects.empty())
          f.vkCmdClearAttachments(cmd, unsigned(at.size()), at.data(),
                                  unsigned(rects.size()), rects.data());
        continue;
      }
      const auto &d = s.draws[o.index];
      if (!d.count || !d.scissor.extent.width || !d.scissor.extent.height)
        continue;
      if (model_skipped_this_frame(d))
        continue;
      cc::geometry::alpha::profile::Scope draw_record_timer(
          d.native_alpha ? cc::geometry::alpha::profile::draw_record_alpha
                         : cc::geometry::alpha::profile::draw_record_other,
          true, alpha_profiling_enabled);
      unsigned vertexCount = d.count, logicalDraws = 1;
      if (combine && !d.model && !d.native_alpha && !d.screen_2d && !d.key.points &&
          d.count % 3 == 0) {
          while (orderAt + 1 < s.order.size()) {
              const auto &next = s.order[orderAt + 1];
              if (next.clear)
                  break;
              const auto &candidate = s.draws[next.index];
              if (std::uint64_t(d.first) + vertexCount != candidate.first ||
                  std::uint64_t(vertexCount) + candidate.count > 0xffffffffULL ||
                  !same_tl(o.index, next.index))
                  break;
              vertexCount += candidate.count;
              ++logicalDraws;
              ++orderAt;
          }
      }
      if (producer_view_observer && !recording_backdrop) {
        cc_mw3_re::testing::ProducerViewObservation observation{};
        observation.stage = cc_mw3_re::testing::ProducerViewStage::backend_group;
        observation.view = d.producer_view;
        observation.first = d.first;
        observation.count = vertexCount;
        observation.logical_draws = logicalDraws;
        observation.combined = logicalDraws > 1;
        observation.tl_combine = combine;
        producer_view_observer->backend(observation);
      }
      const bool model = bool(d.model), lit = !s.hud && sun_lit(d);
      const auto& view = d.producer_view;
      // Blended sprites take the unlit path, except that campaign haze routes
      // fogged ones through the lit shader; both shaders fade them.
      bool soft_edge = !model && soft_edges_possible &&
                       (d.push.mode[0] & mw34::soft_edges::kSoftEdgeFlag) != 0;
      if (d.effects_color) {
        const bool soft_edges_ready =
            soft_edge && sceneColorImage.image && effectsColorImage.image &&
            (soft_depth_current ||
             soft_depth_copies < mw34::soft_edges::kMaxDepthCopiesPerScene);
        if (!effects_reflection_gate.should_run_effects_pass(soft_edges_ready, view)) {
          effects_reflection_gate.reset();
          effects_reflection_draws.clear();
          continue;
        }
      }
      if (soft_edge && !soft_depth_current) {
        if (soft_depth_copies < mw34::soft_edges::kMaxDepthCopiesPerScene) {
          copy_soft_depth();
          current_vp_jitter = {0.f, 0.f};
        } else
          soft_edge = false;
      }
      // Ours (#997): the glass refracts what was drawn before it. Without the
      // copy (no soft edges possible) its shader shows only a faint film.
      // The wet pass sampled the scene before the rain. Refresh it for the glass.
      if (d.scene_color && soft_edge && sceneColorImage.image && (!scene_color_copied || !d.wet_pass)) {
        copy_scene_color(d.wet_pass ? view.projection.near_z : 0.0f);
        current_vp_jitter = {0.f, 0.f};
      }
      if (d.effects_color) {
        if (!soft_edge) {
          effects_reflection_gate.reset();
          effects_reflection_draws.clear();
          continue;
        }
        build_effects_reflection_mask(view);
        current_vp_jitter = {0.f, 0.f};
      }
      if (bridge_config.temporal_jitter && !recording_backdrop) {
        const auto draw_jitter = temporal_jitter_for_draw(s, d, readback_out);
        if (draw_jitter != current_vp_jitter) {
          current_vp_jitter = draw_jitter;
          VkViewport jitter_vp{draw_jitter[0], draw_jitter[1], float(rw), float(rh), 0, 1};
          f.vkCmdSetViewport(cmd, 0, 1, &jitter_vp);
        }
      }
      // Any depth this draw writes is missing from the copy until the next one.
      if (d.key.zenable && d.key.zwrite)
        soft_depth_current = false;
      const unsigned radial_far = uses_world_range(s, d) ? bridge_config.draw_distance : 0;

      const VkPipelineLayout layout =
          (model || lit) ? modelLayout : pipelineLayout;
      const auto draw_pipeline =
          pipeline(d.key, model, d.model && d.model->world, lit, d.model && d.model->gpu_vertices,
                   (d.push.mode[3] & 0x80000000U) != 0, d.screen_2d,
                   bool(d.native_alpha) || (d.model && d.model->gpu_vertices && !lit &&
                                            (d.push.mode[3] & 0x40000000U)));
      f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pipeline);
      f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0,
                                1, &drawSets[o.index], 0, nullptr);
      if (layout == pipelineLayout)
        bind_soft_edge_set();
      if (lit) {
        if (d.normal_texture >= 0)
          ++normal_draws;
        const auto drawSunSet = skin_sets[o.index] ? skin_sets[o.index] : sunSet;
        const std::uint32_t offset = std::uint32_t(o.index * sunStride);
        f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                  1, 1, &drawSunSet, 1, &offset);
        f.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                                  2, 1, &drawNormalSets[o.index], 0, nullptr);
        if (!d.model)
          sun_tl_draws += logicalDraws;
        else if (d.model->world)
          ++sun_world_draws;
        else
          ++sun_model_draws;
      }
      {
        const VkRect2D sc = scaled(d.scissor);
        f.vkCmdSetScissor(cmd, 0, 1, &sc);
      }
      TlPush submitted_tl{};
      bool has_submitted_tl = false;
      if (model) {
        const auto &i = *d.model;
        const auto &b = model_buffers.at(i.geometry->key);
        const bool indexed = !i.geometry->indices.empty();
        if (!b.uploaded ||
            (indexed ? (d.first > b.index_count ||
                        d.count > b.index_count - d.first)
                     : ((!i.world && d.first) || d.count != b.count)))
          throw std::runtime_error("GPU model draw range mismatch");
        if (indexed)
          f.vkCmdBindIndexBuffer(cmd, b.indices.buffer, 0,
                                 VK_INDEX_TYPE_UINT32);
        if (i.world) {
          const VkBuffer buffers[2]{b.local.buffer, vertexBuffer.buffer};
          const VkDeviceSize offsets[2]{0, VkDeviceSize(d.first) * 32};
          f.vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
          boundVertices = b.local.buffer;
        } else if (boundVertices != b.local.buffer) {
          f.vkCmdBindVertexBuffers(cmd, 0, 1, &b.local.buffer, &zero);
          boundVertices = b.local.buffer;
        }
        ModelPush mp{};
        mp.base = d.push;
        // mode.x low bits keep the legacy material flags. ModelPush already
        // occupies Vulkan's guaranteed 128 bytes; its upper half-word carries metres.
        mp.base.mode[0] |= radial_far << 16;
        mp.base.mode[0] |= visibility_flags[o.index];
        mp.camera = i.camera;
        mp.base.target[2] = i.projection[0];
        mp.base.target[3] = i.projection[5];
        mp.projection = {i.projection[1], i.projection[2], i.projection[3],
                         i.projection[4]};
        if (!i.world) {
          mp.base.factor[0] = float((i.color >> 16) & 255) / 255.f;
          mp.base.factor[1] = float((i.color >> 8) & 255) / 255.f;
          mp.base.factor[2] = float(i.color & 255) / 255.f;
          mp.base.factor[3] =
              i.gpu_vertices ? i.geometry_near : i.diagnostic_fog_factor;
        }
        f.vkCmdPushConstants(cmd, layout,
                             VK_SHADER_STAGE_VERTEX_BIT |
                                 VK_SHADER_STAGE_FRAGMENT_BIT,
                             0, sizeof(ModelPush), &mp);
        ++model_draws;
        if (i.world)
          ++world_gpu_draws;
      } else if (d.screen_2d) {
        if (d.first > s.screen_2d_records.size() ||
            d.count > s.screen_2d_records.size() - d.first)
          throw std::runtime_error("GPU screen-2D draw range mismatch");
        if (boundVertices != screen2dBuffer.buffer) {
          f.vkCmdBindVertexBuffers(cmd, 0, 1, &screen2dBuffer.buffer, &zero);
          boundVertices = screen2dBuffer.buffer;
        }
        TlPush tl{d.push, {}, {}, {}, {}};
        tl.soft_edge = d.screen_2d_clip;
        tl.wet_camera1 = d.screen_2d_viewport;
        tl.base.mode[0] |= visibility_flags[o.index];
        tl.base.target[3] = 0;
        f.vkCmdPushConstants(cmd, layout,
                             VK_SHADER_STAGE_VERTEX_BIT |
                                 VK_SHADER_STAGE_FRAGMENT_BIT,
                             0, sizeof(tl), &tl);
        f.vkCmdDraw(cmd, d.screen_2d_vertex_count, d.count, 0, d.first);
        if (!recording_backdrop)
          ++screen_2d_draws;
      } else { // A model draw binds its own VBO; ordinary TL draws must restore
               // theirs.
        // Every ordinary TL pipeline reads the raw fog at binding 2. Binding 0 is covered below:
        // it holds vertexBuffer from the start of the pass, and boundVertices forces a rebind
        // after any model draw replaced it, so only an already-bound vertexBuffer is skipped.
        f.vkCmdBindVertexBuffers(cmd, 2, 1, &fogBuffer.buffer, &zero);
        if (lit) {
          const VkBuffer buffers[2]{vertexBuffer.buffer, normalBuffer.buffer};
          const VkDeviceSize offsets[2]{0, 0};
          f.vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
          boundVertices = vertexBuffer.buffer;
        } else if (boundVertices != vertexBuffer.buffer) {
          f.vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer.buffer, &zero);
          boundVertices = vertexBuffer.buffer;
        }
        TlPush tl{d.push, {}, {}, {}, {}};
        tl.soft_edge[2] = mw34::soft_edges::kFireballBrightness;
        if (d.native_alpha)
            tl.wet_camera1 = d.native_alpha_canvas;
        if (soft_edge && view.projection.near_z > 0 && std::isfinite(view.projection.near_z)) {
          tl.soft_edge[0] = view.projection.near_z;
          tl.soft_edge[1] = mw34::soft_edges::kFadeDistance;
        } else {
          tl.base.mode[0] &= ~(mw34::soft_edges::kSoftEdgeFlag |
                               mw34::soft_edges::kSoftEdgeAdditiveFlag);
        }
        tl.base.mode[0] |= visibility_flags[o.index];
        tl.base.target[3] = 0;
        if (radial_far && view.canvas_available) {
          const auto& p = view.projection;
          const auto& c = view.canvas;
          if (c.width > 0 && c.height > 0 && p.fx_near > 0 && p.fy_near > 0 &&
              p.near_z > 0 && std::isfinite(p.near_z) && std::isfinite(p.fx_near) &&
              std::isfinite(p.fy_near) && std::isfinite(p.cx) && std::isfinite(p.cy)) {
            const float sx = float(s.width) / float(c.width);
            const float sy = float(s.height) / float(c.height);
            tl.radial_projection = {1.f / (p.fx_near * sx * radial_far),
                                    1.f / (p.fy_near * sy * radial_far),
                                    (p.cx - c.x) * sx, (p.cy - c.y) * sy};
            tl.base.target[3] = p.near_z / radial_far;
          }
        }
        if (d.wet_pass) {
          const auto &c = d.wet_camera;
          // Row 0 goes in the texture factor, which an untextured rain draw
          // never reads (the range fog's radial_projection must stay as set:
          // the radial test reads it on every draw).
          tl.base.factor[0] = c[0], tl.base.factor[1] = c[1], tl.base.factor[2] = c[2];
          tl.base.factor[3] = c[9];
          // No range test: the pass lies far beyond the draw distance on
          // purpose (to sort first) and covers the near world too.
          tl.radial_projection = {};
          tl.base.target[3] = 0;
          // Where the sky dome begins (an untextured rain draw has no fog,
          // so its fog colour slot is free).
          tl.base.fog[0] = wet_sky_start();
          tl.base.mode[0] &= ~((1U << 14) | (1U << 15));
          tl.wet_camera1 = {c[3], c[4], c[5], c[10]};
          tl.wet_camera2 = {c[6], c[7], c[8], c[11]};
          tl.soft_edge[1] = d.wet_state[0];
          tl.soft_edge[2] = d.wet_state[1];
          tl.soft_edge[3] = d.wet_state[2];
        }
        f.vkCmdPushConstants(cmd, layout,
                             VK_SHADER_STAGE_VERTEX_BIT |
                                 VK_SHADER_STAGE_FRAGMENT_BIT,
                             0, sizeof(tl), &tl);
        submitted_tl = tl;
        has_submitted_tl = true;
        if (capture_flare_sky && (d.native_sky || d.sky == 1 || d.sky == 2) &&
            d.key.zenable && d.key.zwrite &&
            view.present && view.purpose == ::platform::ProducerPurpose::MainWorld &&
            view.producer_generation &&
            (!flare_sky_generation || flare_sky_generation == view.producer_generation)) {
          flare_sky_generation = view.producer_generation;
          flare_sky_draws.push_back({tl, draw_pipeline, o.index, vertexCount, lit});
        }
      }
      if (d.native_alpha) {
          if (d.native_alpha->arena &&
              (d.native_alpha->buffer_offset > d.native_alpha->arena->capacity ||
               d.native_alpha->size > d.native_alpha->arena->capacity - d.native_alpha->buffer_offset))
              throw std::runtime_error("Native alpha packet escapes its arena generation");
          if (!d.native_alpha->buffer || d.native_alpha_index_offset > d.native_alpha->size ||
              VkDeviceSize(d.count) * 4 > d.native_alpha->size - d.native_alpha_index_offset ||
              d.native_alpha_vertex_offset > d.native_alpha->size ||
              cc::geometry::alpha::capacity * 32 >
                  d.native_alpha->size - d.native_alpha_vertex_offset)
              throw std::runtime_error("Native alpha output lease/range is no longer valid");
          native_alpha_inflight_.push_back(d.native_alpha);
          const auto vertex_offset = d.native_alpha->buffer_offset + d.native_alpha_vertex_offset;
          const auto index_offset = d.native_alpha->buffer_offset + d.native_alpha_index_offset;
          f.vkCmdBindVertexBuffers(cmd, 0, 1, &d.native_alpha->buffer, &vertex_offset);
          boundVertices = d.native_alpha->buffer;
          f.vkCmdBindIndexBuffer(cmd, d.native_alpha->buffer, index_offset,
                                 VK_INDEX_TYPE_UINT32);
          stamp_native_alpha_query();
          f.vkCmdDrawIndexed(cmd, d.count, 1, 0, 0, 0);
          stamp_native_alpha_query();
      } else if (d.screen_2d) {
          // Screen-2D instanced draw already emitted above.
      } else if (d.model && !d.model->geometry->indices.empty())
          f.vkCmdDrawIndexed(cmd, vertexCount, 1, d.first, 0, 0);
      else
        f.vkCmdDraw(cmd, vertexCount, 1,
                    d.model && d.model->world ? 0 : d.first, 0);
      if (d.wet_pass && !d.effects_color) {
        effects_reflection_draws.clear();
        if (soft_edge && sceneColorImage.image && effectsColorImage.image && !s.hud)
          effects_reflection_gate.arm(view);
        else
          effects_reflection_gate.reset();
      } else if (d.effects_color) {
        effects_reflection_gate.reset();
        effects_reflection_draws.clear();
      } else if (effects_reflection_gate.active) {
        if (view.present &&
            (!mw34::world_rain::EffectsReflectionGate::is_main_world_view(view) ||
             view.producer_generation != effects_reflection_gate.producer_generation)) {
          effects_reflection_gate.reset();
          effects_reflection_draws.clear();
        } else if (has_submitted_tl &&
                   effects_reflection_gate.can_collect(model, s.hud, view,
                                                       d.effects_reflection_source)) {
          effects_reflection_draws.push_back(
              {o.index, vertexCount, submitted_tl, d.effects_reflection_source});
          effects_reflection_gate.note_collected();
        }
      }
      if (!recording_backdrop) {
        draws += logicalDraws;
        ++submitted_draws;
        combined_draws += logicalDraws - 1;
        if (d.native_alpha) {
          ++native_alpha_draw_commands_;
          native_alpha_draw_indices_ += vertexCount;
          if (orderAt > 0 && !s.order[orderAt - 1].clear &&
              !s.draws[s.order[orderAt - 1].index].native_alpha)
            ++native_alpha_neighbor_edges_;
          if (orderAt + 1 < s.order.size() && !s.order[orderAt + 1].clear &&
              !s.draws[s.order[orderAt + 1].index].native_alpha)
            ++native_alpha_neighbor_edges_;
        }
      }
    }
    f.vkCmdEndRenderPass(cmd);
    if (!flare_sky_draws.empty())
      record_flare_sky_depth(s, flare_sky_draws, flare_sky_generation,
                             drawSets, drawNormalSets, sunSet, readback_out);
    if (recording_backdrop) {
      barrier(recording_backdrop->color.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    const bool writes_color =
        std::any_of(s.draws.begin(), s.draws.end(),
                    [](const Draw &draw) { return !draw.depth_only; });
    if (!recording_backdrop && writes_color && gameplay_world_open_)
      gameplay_world_drawn_ = true;
    // Tint and weather can be tagged as HUD by legacy draw state. The native
    // gameplay boundary includes them and excludes even depth-tested HUD panels.
    if (!recording_backdrop && writes_color &&
        (gameplay_phase_ == GameplayPhase::world ||
         (gameplay_phase_ == GameplayPhase::implicit &&
          !s.hud && (!worldColor.image || reduced_world_active))))
      quality_world_dirty = true;
    if (reduced_world_active) {
      ++reduced_world_scenes;
      frame_has_reduced_world = true;
    }
    if (readback_out) {
      barrier(colorImage.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image,
              VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
      copy_out_scaled(mw34::depth::offset(size_t(colorBytes)));
      VkMemoryBarrier hb{};
      hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr,
                             0, nullptr);
    }
    in_attachment_layout = !readback_out;
    temporal_replay_helper_.finish();
    // The replay follows the picture, whose uploads and GPU-written vertices it draws.
    const std::array<VkCommandBuffer, 2> scene_commands{cmd, temporal_slot_.replay_commands};
    // The GPU timings end with the last commands, so that they include the replay.
    const VkCommandBuffer last_commands = scene_commands[records_temporal_replay ? 1 : 0];
    if (profile_queries)
      f.vkCmdWriteTimestamp(last_commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            profile_queries, 1);
    scene_trace.on_before_cmd_end(last_commands);
    if (records_temporal_replay)
      check(f.vkEndCommandBuffer(last_commands), "end temporal replay");
    const VkResult scene_end_r = f.vkEndCommandBuffer(cmd);
    scene_trace.on_cmd_ended(scene_end_r);
    check(scene_end_r, "end");
    check(f.vkResetFences(device, 1, &fence), "reset fence");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = records_temporal_replay ? 2 : 1;
    si.pCommandBuffers = scene_commands.data();
    check(scene_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &si, fence); }),
          "submit");
    if (!recording_backdrop && !reduced_world_active)
      output_images_undefined = false;
    // Keep retirement/reuse blocked even when a later readback wait fails.
    scene_pending = true;
    for (const auto &upload : pending_heights) {
      upload.cached->texture.valid = true;
      ++height_uploads;
      height_uploaded_bytes += upload.cached->bytes;
    }
    profile_queries_pending = profile_queries != VK_NULL_HANDLE;
    if (!recording_backdrop) fixture_atlas_submitted();
    if (!recording_backdrop)
      ++scenes;
    if (readback_out) {
      check(vk_trace_.wait_fence(
                trace::Stream::Scene, trace::WaitKind::SceneFenceReadback, [&] {
                  return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                           10000000000ULL);
                }),
            "wait");
      collect_profile_queries();
      vk_trace_.collect_completed(trace::Stream::Scene);
      scene_pending = false;
      copy_back(s);
    }
  }

public:
  struct TiledStorageLimits {
    VkDeviceSize max_range;
    VkDeviceSize offset_alignment;
  };
  // Query the selected GPU's hardware limits, independently of software budgets,
  // so diagnostic fixtures can retain support for smaller-range devices.
  TiledStorageLimits probe_tiled_storage_limits() {
    if (!device)
      init();
    VkPhysicalDeviceProperties properties{};
    f.vkGetPhysicalDeviceProperties(gpu, &properties);
    return {properties.limits.maxStorageBufferRange,
            properties.limits.minStorageBufferOffsetAlignment};
  }
#include "prepared_skinning_probe.inc"
#include "native_alpha_stage.inc"
  [[nodiscard]] bool tiled_lists_device_local() const { return tiledLists.device_local; }
  // For checks: how many memory heaps a working buffer can be placed in (#1214).
  [[nodiscard]] std::size_t cpu_reachable_heaps() const {
    std::set<unsigned> heaps;
    for (unsigned i = 0; i < memory.memoryTypeCount; ++i)
      if (cpu_reachable(memory.memoryTypes[i].propertyFlags))
        heaps.insert(memory.memoryTypes[i].heapIndex);
    return heaps.size();
  }
  // The frontend drains its render worker before updating this CPU snapshot.
  // Diagnostic readback uses the same producer and synchronization as rendering.
  std::vector<std::vector<uint32_t>> probe_tiled_lists(const std::vector<mw34::tiled::View> &views,
                                                       const mw34::effects::Uniform &lights) {
    settle();
    if (!device)
      init();
    mw34::tiled::validate_lights(lights);
    ensure(effectBuffer, sizeof(lights), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    std::memcpy(effectBuffer.mapped, &lights, sizeof(lights));
    prepare_tiled(views);
    VkDeviceSize total_readback_bytes = 0;
    for (size_t i = 0; i < views.size(); ++i)
      total_readback_bytes = std::max(total_readback_bytes,
                                     VkDeviceSize(tiledOffsets[i]) * 4 + tiledLengths[i]);
    if (total_readback_bytes)
      ensure(tiledReadback, total_readback_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxTiledProbe, 0u);
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxTiledProbe);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset tiled probe pool");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin tiled probe");
    aux_trace.on_cmd_began(cmd);
    record_tiled(views);
    if (total_readback_bytes) {
      const VkBufferCopy region{0, 0, total_readback_bytes};
      f.vkCmdCopyBuffer(cmd, tiledLists.buffer, tiledReadback.buffer, 1, &region);
      VkBufferMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
      barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.buffer = tiledReadback.buffer;
      barrier.size = total_readback_bytes;
      f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                            0, 0, nullptr, 1, &barrier, 0, nullptr);
    }
    aux_trace.on_before_cmd_end(cmd);
    const VkResult probe_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(probe_end_r);
    check(probe_end_r, "end tiled probe");
    check(f.vkResetFences(device, 1, &fence), "reset tiled probe fence");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] {
            return f.vkQueueSubmit(queue, 1, &submit, fence);
          }),
          "submit tiled probe");
    scene_pending = true;
    settle();
    std::vector<std::vector<uint32_t>> result;
    for (size_t i = 0; i < views.size(); ++i) {
      result.emplace_back(size_t(tiledLengths[i] / 4));
      std::memcpy(result.back().data(),
                  static_cast<char *>(tiledReadback.mapped) + VkDeviceSize(tiledOffsets[i]) * 4,
                  size_t(tiledLengths[i]));
    }
    return result;
  }
  // The frontend drains its render worker before updating this CPU snapshot.
  // Pipeline topology is fixed at construction; only mission uniforms change.
  void update_lighting_settings(const mw34::sun::Settings &next) {
    if (next.enabled != lighting_settings.enabled ||
        next.normals != lighting_settings.normals)
      throw std::runtime_error(
          "Mission lighting cannot change pipeline topology");
    lighting_settings = next;
  }
  // Copies the resident target images into s.color/s.depth (s sized to the
  // target).
  void fetch_resident(Scene &s) {
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxReadback, 0u);
    finish_world();
    settle();
    if (s.width != width || s.height != height)
      throw std::runtime_error(
          "Readback size differs from the resident target");
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxReadback);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &bi), "begin readback");
    aux_trace.on_cmd_began(cmd);
    const VkDeviceSize pixels = VkDeviceSize(width) * height,
                       colorBytes = pixels * (rgba ? 4 : 2);
    ensure(readback,
           mw34::depth::offset(size_t(colorBytes)) +
               VkDeviceSize(rw) * rh * sizeof(float),
           VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    if (in_attachment_layout || output_images_undefined) {
      barrier(colorImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(depthImage.image,
              output_images_undefined ? VK_IMAGE_LAYOUT_UNDEFINED
                                      : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              output_images_undefined ? 0 : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    copy_out_scaled(mw34::depth::offset(size_t(colorBytes)));
    VkMemoryBarrier hb{};
    hb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr, 0,
                           nullptr);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult rb_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(rb_end_r);
    check(rb_end_r, "end readback");
    check(f.vkResetFences(device, 1, &fence), "reset fence");
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] { return f.vkQueueSubmit(queue, 1, &si, fence); }),
          "submit readback");
    output_images_undefined = false;
    check(vk_trace_.wait_fence(
              trace::Stream::Scene, trace::WaitKind::AuxFenceWait, [&] {
                return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                         10000000000ULL);
              }),
          "wait readback");
    vk_trace_.collect_completed(trace::Stream::Scene);
    in_attachment_layout = false;
    ++readbacks;
    copy_back(s);
  }
  // The caller has waited for GPU writes and sized both output vectors. The
  // readback buffer packs guest color bytes first, then full-raster D32 depth.
  // Depth is sampled and quantized only at the guest boundary.
  // RGB565 quantization deliberately uses integer rounding; preserve this
  // arithmetic.
  void copy_back(Scene &s) {
    const VkDeviceSize pixels = VkDeviceSize(width) * height,
                       colorBytes = pixels * (rgba ? 4 : 2);
    const auto *rd = static_cast<const unsigned char *>(readback.mapped);
    if (s.pom_raw_readback) {
      if (!require_rgba8 || !rgba || rw != width || rh != height ||
          quality_settings.samples_x != 1 || quality_settings.samples_y != 1 || fxaa_enabled())
        throw std::runtime_error("POM raw readback requires an unfiltered full-size RGBA8 target");
      s.pom_rgba8.assign(rd, rd + std::size_t(pixels) * 4);
      s.pom_depth32.resize(std::size_t(pixels));
      std::memcpy(s.pom_depth32.data(), rd + mw34::depth::offset(std::size_t(colorBytes)),
                  std::size_t(pixels) * sizeof(float));
    }
    if (rgba) {
      for (VkDeviceSize i = 0; i < pixels; ++i) {
        const std::uint32_t r = rd[4 * i], g = rd[4 * i + 1], b = rd[4 * i + 2];
        s.color[i] =
            std::uint16_t(((r * 31 + 127) / 255) << 11 |
                          ((g * 63 + 127) / 255) << 5 | ((b * 31 + 127) / 255));
      }
    } else
      std::memcpy(s.color.data(), rd, colorBytes);
    mw34::depth::readback_scaled(s.depth.data(),
                                 rd + mw34::depth::offset(size_t(colorBytes)),
                                 width, height, rw, rh);
  }

private:
  // Enumeration may precede window creation. Advertise a limit every graphics
  // adapter supports, without creating a device before presentation can choose.
  static unsigned unbound_texture_dimension() {
    struct Probe {
      cc_mw3_re::platform::VulkanLoader loader;
      VkInstance instance{};
      PFN_vkDestroyInstance destroy{};
      ~Probe() {
        if (instance && destroy)
          destroy(instance, nullptr);
      }
    } probe;
    if (!probe.loader.load())
      throw std::runtime_error("Vulkan capability loader unavailable");
    const auto get = probe.loader.get_instance_proc_addr();
    if (!get)
      throw std::runtime_error("Vulkan capability entry point unavailable");
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        get(nullptr, "vkCreateInstance"));
    if (!create)
      throw std::runtime_error(
          "Vulkan capability instance entry point unavailable");
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    check(create(&info, nullptr, &probe.instance),
          "create capability instance");
    probe.destroy = reinterpret_cast<PFN_vkDestroyInstance>(
        get(probe.instance, "vkDestroyInstance"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        get(probe.instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        get(probe.instance, "vkGetPhysicalDeviceProperties"));
    const auto queues =
        reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
            get(probe.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    if (!probe.destroy || !enumerate || !properties || !queues)
      throw std::runtime_error("Vulkan capability functions unavailable");
    unsigned count{};
    check(enumerate(probe.instance, &count, nullptr),
          "enumerate capability adapters");
    std::vector<VkPhysicalDevice> adapters(count);
    check(enumerate(probe.instance, &count, adapters.data()),
          "read capability adapters");
    unsigned limit{};
    for (unsigned index = 0; index < count; ++index) {
      unsigned queue_count{};
      queues(adapters[index], &queue_count, nullptr);
      std::vector<VkQueueFamilyProperties> families(queue_count);
      queues(adapters[index], &queue_count, families.data());
      const bool graphics =
          std::any_of(families.begin(), families.end(), [](const auto &family) {
            return family.queueCount &&
                   (family.queueFlags & VK_QUEUE_GRAPHICS_BIT);
          });
      if (!graphics)
        continue;
      VkPhysicalDeviceProperties device_properties{};
      properties(adapters[index], &device_properties);
      const auto supported = device_properties.limits.maxImageDimension2D;
      limit = limit ? std::min(limit, supported) : supported;
    }
    if (!limit)
      throw std::runtime_error(
          "No graphics adapter supplies Vulkan texture limits");
    return limit;
  }
  const bool require_rgba8;
  const WindowSurface surface_source;
  const Quality quality_settings;
  const bool use_gpu_models;
  mw34::sun::Settings lighting_settings;
  cc_mw3_re::RendererBridgeConfig bridge_config{};
  mw34::effects::Settings effects_settings{};
  DxgiPresent dxgi;
  // Keep the entry-point macro lists together for loader auditing.
  // clang-format off
    struct Fns {
#define MW34_VK_FNS(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkEnumerateDeviceExtensionProperties)
#if defined(_WIN32)
#define MW34_VK_WIN32_WSI_FNS(X) X(vkCreateWin32SurfaceKHR)
#else
#define MW34_VK_WIN32_WSI_FNS(X)
#endif
#define MW34_VK_WSI_FNS(X) MW34_VK_WIN32_WSI_FNS(X) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)
#define MW34_VK_SWAP_FNS(X) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) \
    X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCmdBlitImage) X(vkCmdClearColorImage)
#define MW34_VK_DEV_FNS(X) X(vkDestroyDevice) X(vkDeviceWaitIdle) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkBindImageMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateImage) X(vkDestroyImage) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler) X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreatePipelineCache) X(vkDestroyPipelineCache) X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkCmdDispatch) X(vkCmdUpdateBuffer) X(vkDestroyPipeline) X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) \
    X(vkCmdCopyBuffer) X(vkCmdCopyImage) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) \
    X(vkCmdBindIndexBuffer) X(vkCmdDrawIndexed) X(vkCmdPushConstants) X(vkCmdDraw) X(vkCmdClearAttachments) X(vkCmdBindVertexBuffers) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCreateFence) \
    X(vkDestroyFence) X(vkResetFences) X(vkQueueSubmit) X(vkWaitForFences) X(vkGetFenceStatus) \
    X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkGetQueryPoolResults) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp)
#define MW34_VK_DECL(n) PFN_##n n{};
        MW34_VK_FNS(MW34_VK_DECL) MW34_VK_DEV_FNS(MW34_VK_DECL) MW34_VK_WSI_FNS(MW34_VK_DECL) MW34_VK_SWAP_FNS(MW34_VK_DECL)
    } f;
  // clang-format on
  // Handle records are explicitly destroyed by Renderer; they are not
  // independent RAII owners and must not be copied out and freed separately.
  // Staging buffers use coherent mapped memory, so fence completion needs no
  // invalidate call.
  struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    VkDeviceSize size{};
    void *mapped{};
    bool device_local{};
    VkDeviceSize memory_offset{}, memory_size{}, memory_alignment{1};
  };
#include "tiled_light_gpu.inc"
#include "gpu_hang_test.inc"
  struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
  };
  struct Tex {
    VkImage image{};
    VkDeviceMemory memory{};
    VkDeviceSize memory_offset{}, memory_size{}, memory_alignment{1};
    VkImageView view{};
    unsigned width{}, height{}, levels{1};
    std::uint64_t hash{};
    // Authenticated source comparisons for relief; independent of upload hash,
    // which is a monotonically assigned version in native frontend scenes.
    std::uint64_t source_rgb565_hash{}, source_rgba8_hash{};
    bool valid{};
    // render_frame_ of the last frame that created or drew this texture;
    // textures unused for long enough are freed when video memory runs out (#496).
    std::uint64_t last_used_frame{};
    // Set when the image is made; the texture memory line sums by it (#518).
    TextureSource source{};
    // How the image stores texels: RGBA8, one of the 16-bit formats (#518), or
    // a normal map's red and green (#1008).
    mw34::texture_staging::Pack16 pack{};
  };
  // One texture a frame uploads: the format it was staged in and where its
  // staged texels start in the shared upload buffer.
  struct TextureUpload {
    Tex *tex{};
    const TextureRef *ref{};
    mw34::texture_staging::Pack16 pack{};
    VkDeviceSize offset{};
  };
#include "parallax_gpu.inc"
  cc_mw3_re::platform::VulkanLoader loader;
  VkInstance instance{};
  VkPhysicalDevice gpu{};
  VkPhysicalDeviceMemoryProperties memory{};
  VkDevice device{};
  VkQueue queue{};
  VkPhysicalDeviceFeatures enabled_device_features_{};
  std::uint32_t instance_api_version_{};
  mw34::fsr::Fsr4DeviceFeatures fsr4_features_;
  std::atomic<bool> fsr_failed_{false};
  bool fsr4_enabled_{}; // the device was created with everything FSR 4 needs
  std::vector<std::string> enabled_device_extensions_;
  unsigned family{}, width{}, height{}, descriptorCapacity{};
  bool queue_supports_compute_{};
  bool rgba{};
  Buffer upload, readback, vertexBuffer, normalBuffer, fogBuffer, texUpload, sunBuffer, skinBuffer,
      effectBuffer;
  VkDeviceSize sunStride{}, skinRange{};
  VkDescriptorSetLayout sunSetLayout{}, normalSetLayout{};
  VkShaderModule sunWorldVert{}, sunModelVert{}, sunTlVert{}, sunFrag{}, nativeGeometryVert{},
      nativeTransparentVert{}, nativeAlphaVert{}, sunNativeAlphaVert{};
  // Optional sun shadow map. Casters are GPU replacement models only.
  struct ShadowCaster {
    VkBuffer buffer{};
    unsigned count{};
    std::array<float, 12> rows{};
  };
  struct ShadowFrame {
    bool active{}, reused{};
    mw34::sun::ShadowView view;
    std::vector<ShadowCaster> casters;
  };
  mw34::sun::ShadowView lastShadowView;
  unsigned scenesSinceShadow{~0u};
  // Per-batch choice between reusing the map and building one (see
  // shadow_anchor.hpp), and the camera of the latest batch that held the
  // world, which objects-only batches build around.
  mw34::sun::ShadowAnchor shadowAnchor;
  mw34::sun::Tl lastWorldCamera{};
  VkImage shadowImage{};
  VkDeviceMemory shadowMemory{};
  VkImageView shadowView{};
  VkSampler shadowSampler{};
  VkRenderPass shadowPass{};
  VkFramebuffer shadowFramebuffer{};
  VkPipelineLayout shadowLayout{};
  VkPipeline shadowPipeline{};
  VkShaderModule shadowVert{};
  void init_shadow() {
    const auto &sun = lighting_settings;
    const unsigned size = sun.shadows ? sun.shadow_size : 1;
    VkFormat format = VK_FORMAT_D32_SFLOAT;
    VkFormatProperties fp{};
    f.vkGetPhysicalDeviceFormatProperties(gpu, format, &fp);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((fp.optimalTilingFeatures & need) != need) {
      format = VK_FORMAT_D16_UNORM;
      f.vkGetPhysicalDeviceFormatProperties(gpu, format, &fp);
      if ((fp.optimalTilingFeatures & need) != need)
        throw std::runtime_error(
            "GPU cannot render and sample a sun shadow depth map");
    }
    const bool linear =
        (fp.optimalTilingFeatures &
         VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    VkPhysicalDeviceProperties p{};
    f.vkGetPhysicalDeviceProperties(gpu, &p);
    if (size > p.limits.maxImageDimension2D ||
        size > p.limits.maxFramebufferWidth ||
        size > p.limits.maxFramebufferHeight)
      throw std::runtime_error("Sun shadow map size exceeds the GPU limit");
    image(shadowImage, shadowMemory, shadowView, size, size, format,
          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT);
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = si.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.compareEnable = VK_TRUE;
    si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    check(f.vkCreateSampler(device, &si, nullptr, &shadowSampler),
          "sun shadow sampler");
    if (!sun.shadows)
      return; // 1x1 placeholder keeps the sun descriptor set valid.
    VkAttachmentDescription at{};
    at.format = format;
    at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    at.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAttachmentReference dr{0,
                             VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.pDepthStencilAttachment = &dr;
    // Previous scene's receiver reads -> depth writes -> this scene's receiver
    // reads.
    std::array<VkSubpassDependency, 2> dep{};
    dep[0] = {VK_SUBPASS_EXTERNAL,
              0,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              0,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              0};
    dep[1] = {0,
              VK_SUBPASS_EXTERNAL,
              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
              VK_ACCESS_SHADER_READ_BIT,
              0};
    VkRenderPassCreateInfo rpi{};
    rpi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpi.attachmentCount = 1;
    rpi.pAttachments = &at;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sp;
    rpi.dependencyCount = 2;
    rpi.pDependencies = dep.data();
    check(f.vkCreateRenderPass(device, &rpi, nullptr, &shadowPass),
          "sun shadow render pass");
    VkFramebufferCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = shadowPass;
    fi.attachmentCount = 1;
    fi.pAttachments = &shadowView;
    fi.width = fi.height = size;
    fi.layers = 1;
    check(f.vkCreateFramebuffer(device, &fi, nullptr, &shadowFramebuffer),
          "sun shadow framebuffer");
    VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT, 0, 48};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    check(f.vkCreatePipelineLayout(device, &pli, nullptr, &shadowLayout),
          "sun shadow pipeline layout");
    VkPipelineShaderStageCreateInfo st{};
    st.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st.stage = VK_SHADER_STAGE_VERTEX_BIT;
    st.module = shadowVert;
    st.pName = "main";
    VkVertexInputBindingDescription vb{0, sizeof(ModelVertex),
                                       VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription va{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo vi{};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &vb;
    vi.vertexAttributeDescriptionCount = 1;
    vi.pVertexAttributeDescriptions = &va;
    VkPipelineInputAssemblyStateCreateInfo ia{};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp{0, 0, float(size), float(size), 0, 1};
    VkRect2D sc{{0, 0}, {size, size}};
    VkPipelineViewportStateCreateInfo vps{};
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;
    // Two-sided: replacement meshes are not guaranteed closed. Slope bias
    // plus the receiver's normal offset/bias avoid self-shadow acne.
    VkPipelineRasterizationStateCreateInfo rs{};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1;
    rs.depthBiasEnable = VK_TRUE;
    rs.depthBiasSlopeFactor = 1.5f;
    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{};
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendStateCreateInfo bs{};
    bs.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    VkGraphicsPipelineCreateInfo gi{};
    gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gi.stageCount = 1;
    gi.pStages = &st;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vps;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &bs;
    gi.layout = shadowLayout;
    gi.renderPass = shadowPass;
    check(f.vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gi, nullptr,
                                      &shadowPipeline),
          "sun shadow pipeline");
    MW3_LOG(I,
                 "Sun shadows: %ux%u %s map, range +-%.1f, receiver bias %.3f, "
                 "darkness %.2f, %s PCF; GPU replacement models cast\n",
                 size, size, format == VK_FORMAT_D32_SFLOAT ? "D32" : "D16",
                 double(sun.shadow_range), double(sun.shadow_bias),
                 double(sun.shadow_darkness), linear ? "bilinear" : "point");
  }
  // Centre on the active world camera (from its visible TL receivers),
  // pushed half a range ahead horizontally, then gather each visible GPU
  // replacement draw once with its sun-clip transform.
  ShadowFrame prepare_shadow(const Scene &s, const mw34::sun::Settings &sun) {
    ShadowFrame frame;
    if (!sun.shadows || s.hud)
      return frame;
    // MW3 may draw terrain and mechs in separate BeginScene/EndScene
    // batches. A batch without casters (or without a camera reference)
    // samples the latest map with that map's exact sun transform.
    if (scenesSinceShadow != ~0u)
      ++scenesSinceShadow;
    shadowAnchor.begin_scene();
    auto reuse = [&] {
      if (scenesSinceShadow <= 8) {
        frame.active = frame.reused = true;
        frame.view = lastShadowView;
        ++sun_shadow_reused;
      }
      return frame;
    };
    // The region follows the world camera. A lit TL receiver carries it
    // directly; otherwise a GPU model draw's view stands in, a world draw
    // (terrain) before an object draw (mechs, props). Sky and haze draws
    // (d.sky) are skipped: apply_atmosphere gave them a view borrowed from a
    // nearby receiver, often a mech, so they say nothing about whether this
    // batch holds the world.
    using Anchor = mw34::sun::ShadowAnchor;
    // Views of the model draws asked about, kept so the chosen one is not
    // computed twice.
    std::map<std::size_t, std::optional<mw34::sun::Tl>> model_views;
    WorldCameraInverse inverses;
    const auto choice = Anchor::choose_view(
        s.draws.size(),
        [&](std::size_t at) {
          const auto &d = s.draws[at];
          return Anchor::role_for(sun_lit(d), d.sky, d.sun_tl != nullptr, d.model != nullptr,
                                  d.model && d.model->world);
        },
        [&](std::size_t at) {
          const auto &view = model_views[at] = model_tl_view(*s.draws[at].model, inverses);
          return view.has_value();
        });
    const Anchor::Batch batch = choice.batch;
    const mw34::sun::Tl *camera = nullptr;
    if (choice.draw != Anchor::kNoDraw) {
      const auto &chosen = s.draws[choice.draw];
      camera = chosen.sun_tl ? chosen.sun_tl.get() : &*model_views.at(choice.draw);
    }
    // See shadow_anchor.hpp for why objects-only batches (the damage
    // schematic's mech, or the player's mech in a scene of its own) reuse
    // the world's map or build around the world camera.
    const Anchor::Action action = shadowAnchor.choose(batch);
    if (action == Anchor::Action::reuse)
      return reuse();
    if (batch == Anchor::Batch::world)
      lastWorldCamera = *camera;
    if (action == Anchor::Action::build_world_view)
      camera = &lastWorldCamera;
    const auto &m = camera->camera_world;
    std::array<double, 3> centre{m[3], m[7], m[11]};
    const double fx = m[2], fz = m[10], fl = std::sqrt(fx * fx + fz * fz);
    if (fl > 1e-6) {
      centre[0] += fx / fl * sun.shadow_range * .5;
      centre[2] += fz / fl * sun.shadow_range * .5;
    }
    frame.view = mw34::sun::shadow_view(centre, sun);
    std::set<std::pair<VkBuffer, std::array<float, 12>>> seen;
    const double margin = 1 + 64.0 / sun.shadow_range;
    unsigned ahead = 0, outside = 0;
    // Mixed seams previously used TL draws and did not cast sun shadows.
    // Keep that policy until the shadow pipeline consumes bone palettes too.
    for (const auto &d : s.draws) {
      if (!d.model || d.model->world || d.model->skin || !d.count || !sun_lit(d))
        continue;
      if (model_skipped_this_frame(d))
        continue;
      const auto &i = *d.model;
      const auto &b = model_buffers.at(i.geometry->key);
      const auto rows = mw34::sun::shadow_caster(frame.view, i.sun_world);
      if (std::abs(rows[3]) > margin || std::abs(rows[7]) > margin) {
        ++outside;
        continue;
      }
      if (!seen.insert({b.local.buffer, rows}).second)
        continue;
      frame.casters.push_back({b.local.buffer, b.count, rows});
      if ((i.sun_world[3] - m[3]) * fx + (i.sun_world[11] - m[11]) * fz > 0)
        ++ahead;
    }
    unsigned terrain_triangles = 0;
    for (const auto &source : terrain_shadow_sources_) {
      if (!source.built || !source.slot->matched.load(std::memory_order_acquire))
        continue;
      for (const auto &caster : source.tiles) {
        const auto found = model_buffers.find(caster.geometry.key);
        if (found == model_buffers.end() || !found->second.local.buffer)
          continue;
        const auto rows = mw34::sun::shadow_caster(frame.view, caster.world);
        // rows[3] and rows[7] are the tile centre across the map, -1..1 over
        // +-shadow_range. A tile further out than its own radius cannot touch
        // the map: the sun's orthographic projection clips it sideways.
        const double terrain_margin = margin + caster.radius / sun.shadow_range;
        if (std::abs(rows[3]) > terrain_margin || std::abs(rows[7]) > terrain_margin) {
          ++outside;
          continue;
        }
        found->second.last_used_frame = render_frame_;
        terrain_triangles += found->second.count / 3;
        frame.casters.push_back({found->second.local.buffer, found->second.count, rows});
      }
    }
    frame.active = !frame.casters.empty();
    if (!frame.active)
      return reuse();
    if (const char *audit = bridge_config.sun_shadow_audit.empty()
                                ? nullptr
                                : bridge_config.sun_shadow_audit.c_str();
        audit && std::strtoull(audit, nullptr, 10) == sun_shadow_scenes) {
      MW3_LOG(I,
                   "Sun shadow audit scene %llu camera %.2f %.2f %.2f\n",
                   (unsigned long long)sun_shadow_scenes, m[3], m[7], m[11]);
      for (const auto &d : s.draws) {
        if (!d.model || d.model->world || d.model->skin || !d.count || !sun_lit(d))
          continue;
        const auto &w = d.model->sun_world;
        std::array<double, 3> lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
        for (const auto &v : d.model->geometry->vertices)
          for (unsigned r = 0; r < 3; ++r) {
            const double x = w[r * 4] * v.x + w[r * 4 + 1] * v.y +
                             w[r * 4 + 2] * v.z + w[r * 4 + 3];
            lo[r] = std::min(lo[r], x);
            hi[r] = std::max(hi[r], x);
          }
        MW3_LOG(I,
                     "  caster key %016llx verts %zu world x %.2f..%.2f y "
                     "%.2f..%.2f z %.2f..%.2f\n",
                     (unsigned long long)d.model->geometry->key,
                     d.model->geometry->vertices.size(), lo[0], hi[0], lo[1],
                     hi[1], lo[2], hi[2]);
      }
    }
    if (frame.active) {
      lastShadowView = frame.view;
      scenesSinceShadow = 0;
      shadowAnchor.map_built(action);
    }
    if (frame.active &&
        (sun_shadow_scenes < 3 || sun_shadow_scenes % 600 == 0)) {
      MW3_LOG(
          I,
          "Sun shadow scene %llu: camera %.2f %.2f %.2f forward %.3f %.3f, "
          "casters %zu (%u ahead, %u outside region), texel %.4f, "
          "terrain triangles %u\n",
          (unsigned long long)sun_shadow_scenes, m[3], m[7], m[11], fx, fz,
          frame.casters.size(), ahead, outside, frame.view.texel, terrain_triangles);
      // Projection contract: screen = centre + scale * camera.xy / camera.z for
      // both receiver kinds.
      const auto &tp = camera->projection;
      MW3_LOG(I, "  TL receivers: scale %.3f %.3f centre %.2f %.2f\n",
                   double(tp[1]) * tp[0], double(tp[2]) * tp[0], tp[3], tp[4]);
      for (const auto &d : s.draws)
        if (d.model && !d.model->world && sun_lit(d)) {
          const auto &p = d.model->projection;
          const auto &w = d.model->sun_world;
          MW3_LOG(I,
                       "  GPU model: scale %.3f %.3f centre %.2f %.2f, camera "
                       "origin %.2f %.2f %.2f, world origin %.2f %.2f %.2f\n",
                       double(p[1]) * p[0], double(p[2]) * p[0], p[3], p[4],
                       d.model->camera[3], d.model->camera[7],
                       d.model->camera[11], w[3], w[7], w[11]);
          break;
        }
    }
    return frame;
  }
  std::array<float, 12> skyEye{};
  bool skyEyeValid{};
  void apply_atmosphere(Scene &s, const mw34::sun::Settings &sun) {
    skyEyeValid = false;
    if (!sun.enabled || s.hud ||
        (!sun.sky_active && !sun.haze_active && !sun.sky_shading &&
         !sun.suppress_sky))
      return;
    // Sky shading: each far draw takes the camera of the nearest TL/model
    // receiver in submission order (the same view), else the next one after it.
    std::vector<std::shared_ptr<const mw34::sun::Tl>> view(s.draws.size());
    if (sun.sky_shading) {
      WorldCameraInverse inverses;
      std::shared_ptr<const mw34::sun::Tl> current;
      for (const auto &o : s.order)
        if (!o.clear) {
          const auto &d = s.draws[o.index];
          if (d.sun_tl)
            current = d.sun_tl;
          else if (d.model && (d.model->world || d.model->sun_eligible)) {
            const auto model_view = model_tl_view(*d.model, inverses);
            if (model_view && (!current || current->camera_world != model_view->camera_world ||
                               current->projection != model_view->projection))
              current = std::make_shared<mw34::sun::Tl>(*model_view);
          }
          view[o.index] = current;
        }
      // Only draws before the first receiver are still empty. The next receiver
      // after each of them is that first receiver, whose view the pass above set.
      std::shared_ptr<const mw34::sun::Tl> first_view;
      for (const auto &o : s.order)
        if (!o.clear && view[o.index]) {
          first_view = view[o.index];
          break;
        }
      for (const auto &o : s.order)
        if (!o.clear && !view[o.index])
          view[o.index] = first_view;
      // The scene's own eye, without the move a repeated map block was drawn with.
      const auto use_eye_of = [&](const Draw &draw, const std::array<float, 12> &camera_world) {
        skyEye = camera_world;
        for (unsigned axis = 0; axis < 3; ++axis)
          skyEye[axis * 4 + 3] -= draw.producer_view.wrap_offset[axis];
        skyEyeValid = true;
      };
      for (const auto &d : s.draws) {
        if (d.sun_tl) {
          use_eye_of(d, d.sun_tl->camera_world);
          break;
        }
        if (d.model && (d.model->world || d.model->sun_eligible)) {
          if (const auto eye = model_camera_world(*d.model, inverses)) {
            use_eye_of(d, *eye);
            break;
          }
        }
      }
    }
    for (size_t at = 0; at < s.draws.size(); ++at) {
      auto &d = s.draws[at];
      // Status previews use original fog colour/factors for per-part damage
      // tint.
      if (d.condition_schematic)
          continue;
      // Unlit fogged world draws (not sky) keep their colours but take the
      // directional haze.
      if (d.sky_view)
        view[at] = d.sky_view;
      const bool routable = (sun.sky_shading || effects_settings.enabled) &&
                            view[at] && !d.model && !d.sun_tl && d.count &&
                            (d.push.mode[0] & 16);
      if (sun.haze_active && (d.native_sky || (d.push.mode[0] & 16))) {
        const auto color = mw34::sun::fog_color(sun, {d.push.fog[0], d.push.fog[1], d.push.fog[2]});
        std::copy(color.begin(), color.end(), d.push.fog);
        ++haze_draws;
      }
      if (routable && d.key.blend && !d.native_sky) {
        d.sky = 3;
        d.sun_tl = view[at];
        ++haze_routed;
        continue;
      }
      const bool cloud_detail_draw =
          d.detail_role == 3 && mw34::detail::enabled(3, s.detail_settings);
      if (d.model ||
          (!d.native_sky && (d.sun_tl || d.key.blend)) ||
          !d.count ||
          (d.texture >= 0 && !sun.sky_active && !sun.sky_shading &&
           !sun.suppress_sky) ||
          (d.texture < 0 && !sun.haze_active && !sun.sky_shading &&
           !sun.suppress_sky))
        continue;
      const bool distant = d.native_sky || mw34::sky::backdrop(
          s.vertices.data() + size_t(d.first) * 32, size_t(d.count) * 32,
          d.detail_role, d.texture >= 0, d.key.zwrite != 0);
      if (!distant) {
        if (routable) {
          d.sky = 3;
          d.sun_tl = view[at];
          ++haze_routed;
        }
        continue;
      }
      if (sun.suppress_sky) {
        d.count = 0;
        continue;
      }
      if ((sun.sky_shading || cloud_detail_draw) && view[at]) {
        d.sky = d.texture < 0 ? 2 : 1;
        d.sun_tl = view[at];
        if (d.sky_view)
          ++sky_own_view;
        if (d.texture < 0)
          ++horizon_draws;
        else {
          ++sky_draws;
          ++sky_tinted;
        }
        continue;
      }
      if (d.texture < 0) {
        // Untextured far backdrop below the dome: the horizon band takes the
        // haze colour.
        for (unsigned v = d.first; v < d.first + d.count; ++v) {
          std::uint32_t c;
          unsigned char *at = s.vertices.data() + size_t(v) * 32 + 16;
          std::memcpy(&c, at, 4);
          std::uint32_t out = c & 0xff000000u;
          for (unsigned i = 0; i < 3; ++i) {
            const unsigned shift = 16 - 8 * i;
            const float x = sun.haze_manual
                                ? sun.haze_color[i] * 255.f
                                : float((c >> shift) & 255) * sun.haze_scale[i];
            out |=
                std::uint32_t(std::lround(std::fmin(255.f, std::fmax(0.f, x))))
                << shift;
          }
          std::memcpy(at, &out, 4);
        }
        ++horizon_draws;
        continue;
      }
      ++sky_draws;
      const std::uint32_t w = d.push.mode[1], op = w & 255, a1 = (w >> 8) & 255,
                          a2 = (w >> 16) & 255;
      auto diffuse = [](std::uint32_t a) { return (a & 15) <= 1 && !(a & 48); };
      if (op == 1 || (op == 2 && diffuse(a1)) || (op == 3 && diffuse(a2)) ||
          ((op >= 4 && op <= 6) && (diffuse(a1) || diffuse(a2)))) {
        for (unsigned v = d.first; v < d.first + d.count; ++v) {
          std::uint32_t c;
          unsigned char *at = s.vertices.data() + size_t(v) * 32 + 16;
          std::memcpy(&c, at, 4);
          std::uint32_t out = c & 0xff000000u;
          for (unsigned i = 0; i < 3; ++i) {
            const unsigned shift = 16 - 8 * i;
            const float x = float((c >> shift) & 255) * sun.sky_tint[i];
            out |= std::uint32_t(std::lround(std::fmin(255.f, x))) << shift;
          }
          std::memcpy(at, &out, 4);
        }
        ++sky_tinted;
      } else if (op == 2 && (a1 & 63) == 2) {
        d.push.mode[1] =
            4u | (2u << 8) | (3u << 16); // MODULATE(TEXTURE, TFACTOR)
        for (unsigned i = 0; i < 3; ++i)
          d.push.factor[i] = sun.sky_tint[i];
        ++sky_tinted;
      } else
        ++sky_untinted;
    }
  }
  void record_shadow(const ShadowFrame &frame) {
    const unsigned size = lighting_settings.shadow_size;
    VkClearValue clear{};
    clear.depthStencil.depth = 1.f;
    VkRenderPassBeginInfo rb{};
    rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass = shadowPass;
    rb.framebuffer = shadowFramebuffer;
    rb.renderArea = {{0, 0}, {size, size}};
    rb.clearValueCount = 1;
    rb.pClearValues = &clear;
    f.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    f.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline);
    VkBuffer bound{};
    const VkDeviceSize zero = 0;
    for (const auto &c : frame.casters) {
      if (c.buffer != bound) {
        f.vkCmdBindVertexBuffers(cmd, 0, 1, &c.buffer, &zero);
        bound = c.buffer;
      }
      f.vkCmdPushConstants(cmd, shadowLayout, VK_SHADER_STAGE_VERTEX_BIT, 0, 48,
                           c.rows.data());
      f.vkCmdDraw(cmd, c.count, 1, 0, 0);
    }
    f.vkCmdEndRenderPass(cmd);
    ++sun_shadow_scenes;
    sun_shadow_casters += frame.casters.size();
  }
  std::map<std::uint64_t, std::uint64_t> sunChecked;
  bool sun_lit(const Draw &d) const {
      return lighting_settings.enabled && (!d.native_alpha || d.sky == 3) &&
             (d.sky || d.sun_tl || (d.model && d.model->sun_eligible));
  }

public:
  static bool screen_2d_rounding_supported(const VkPhysicalDeviceFloatControlsProperties &p) {
    // The module requests RTE only for FP32. Conservatively require independent
    // FP32 control; never impose unqueried modes on other widths under NONE.
    return p.shaderRoundingModeRTEFloat32 &&
           (p.roundingModeIndependence == VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_32_BIT_ONLY ||
            p.roundingModeIndependence == VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL);
  }
  void set_screen_2d_rounding_unsupported_for_test(bool independence) {
    if (independence)
      screen_2d_float_controls_.roundingModeIndependence = VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE;
    else
      screen_2d_float_controls_.shaderRoundingModeRTEFloat32 = VK_FALSE;
  }
  const char *screen_2d_unavailable_reason() const noexcept {
    if (!screen_2d_rounding_supported(screen_2d_float_controls_))
      return "float32-rte-unsupported";
    return screen2dVert ? nullptr : "pipeline-unavailable";
  }
  bool screen_2d_available() const noexcept {
    return screen_2d_unavailable_reason() == nullptr;
  }
  std::uint64_t screen_2d_draws{};
  std::uint64_t sun_world_draws{}, sun_model_draws{}, sun_tl_draws{},
      sun_shadow_scenes{}, sun_shadow_casters{}, sun_shadow_reused{},
      sky_draws{}, sky_tinted{}, sky_untinted{}, haze_draws{}, horizon_draws{},
      haze_routed{}, sky_own_view{};

private:
  struct ModelBuffer {
    Buffer local, staging, indices, index_staging;
    std::weak_ptr<const cc::geometry::Resource> source;
    unsigned index_count{};
    std::uint64_t hash{};
    unsigned count{};
    bool uploaded{};
    // render_frame_ of the last frame that drew or warmed this model; buffers
    // unused for long enough are freed first when video memory runs out (#496).
    std::uint64_t last_used_frame{};
  };
  std::map<std::uint64_t, ModelBuffer> model_buffers;
  std::vector<TerrainShadowSource> terrain_shadow_sources_;
  // Counts render() calls; the clock for ModelBuffer::last_used_frame.
  std::uint64_t render_frame_{};
  // Frames a model or texture must go undrawn before it may be freed to make
  // room. render_frame_ counts render() calls, and a displayed frame usually
  // makes two or more (world, HUD, zoom), so this is a few seconds of play:
  // nothing on screen or just behind the player is freed.
  static constexpr std::uint64_t kFreeAgeFrames = 300;
  // Textures freed during play whose pixels haven't come back yet (#496). The
  // frontend keeps every texture's pixels but sends them only when it holds no
  // upload receipt; until a frame brings them, the texture draws white.
  // Touched only by render(), so only on the render worker when one runs.
  std::set<std::uint64_t> textures_awaiting_pixels_;
  // Models and textures that still didn't fit, with the render_frame_ from
  // which they may be tried again. Each try copies the whole model or texture
  // into staging before the card refuses it, and a frame can ask for one
  // geometry in hundreds of draws and several passes, so while the card stays
  // full each is tried once every kRetryAfterFrames.
  std::map<std::uint64_t, std::uint64_t> model_retry_at_, texture_retry_at_;
  static constexpr std::uint64_t kRetryAfterFrames = 30;
  // Whether this frame already freed what it could.
  std::uint64_t freed_at_frame_{~std::uint64_t(0)};
  // Keys freed since the frontend last asked, so it can drop their receipts.
  // render() runs on the render worker while the game thread builds later
  // frames (up to 8 queued), hence the lock; frames already queued without the
  // pixels draw white. The flag keeps the common case to one atomic load.
  std::mutex freed_texture_mutex_;
  std::vector<std::uint64_t> freed_texture_keys_;
  // On its own cache line: the game thread reads it for every texture it binds, and must
  // not wait each time the render worker writes a neighbouring member.
  alignas(64) std::atomic<bool> freed_textures_waiting_{false};
  alignas(64) char after_freed_textures_waiting_{};
  // Play-time video memory figures (#496), logged once and then at most once a minute.
  std::chrono::steady_clock::time_point video_memory_full_logged_at_{};
  std::size_t video_memory_full_log_count_{};
  // Palette bones uploaded by the last scene render, including the identity bone at index 0.
  std::size_t frame_skin_bones_{};
#include "fixture_shadow_stage.inc"
  Image colorImage, depthImage;
  // A copy of the scene depth that effect sprites read to fade where they
  // meet a surface (#892). The live depth cannot be read while the render
  // pass writes it, so the pass is paused for the copy. Made with the sun
  // lighting path, which is the only one that softens sprites.
  Image softDepthImage;
  VkImageLayout softDepthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  // Ours (#997): the scene colour copy for the world rain's cockpit glass,
  // binding 1 of the same set (render size, the colour image's format).
  Image sceneColorImage;
  VkImageLayout sceneColorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  // Ours (#997): the scene's colour after the effects, bound beside the first copy.
  Image effectsColorImage;
  VkImageLayout effectsColorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  // Set 1 of the unlit pipeline layout: the depth copy, in its own small pool
  // so material pools are unchanged. One set, rewritten when the image is.
  VkDescriptorSetLayout softDepthSetLayout{};
  VkDescriptorPool softDepthPool{};
  VkDescriptorSet softDepthSet{};
  void create_soft_edge_set() {
    // The wet ground's compute step (wet_ground_stage.inc) uses the same set.
    constexpr VkShaderStageFlags stages =
        VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[4] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stages, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = 4;
    li.pBindings = bindings;
    check(f.vkCreateDescriptorSetLayout(device, &li, nullptr, &softDepthSetLayout),
          "soft edge descriptor layout");
    const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = 1;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    check(f.vkCreateDescriptorPool(device, &pi, nullptr, &softDepthPool),
          "soft edge descriptor pool");
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = softDepthPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &softDepthSetLayout;
    check(f.vkAllocateDescriptorSets(device, &ai, &softDepthSet), "soft edge descriptor set");
    ensure_device_buffer(wet_frame_, kWetFrameBytes,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkDescriptorBufferInfo wet_frame{wet_frame_.buffer, 0, kWetFrameBytes};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = softDepthSet;
    write.dstBinding = 3;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &wet_frame;
    f.vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    create_wet_prepare();
    update_soft_edge_set();
  }
  void update_soft_edge_set() noexcept {
    if (!softDepthSet || !softDepthImage.view || !sceneColorImage.view || !effectsColorImage.view)
      return;
    const auto nearest_it = samplers.find((3U << 4) | (3U << 8));
    const auto linear_it = samplers.find(3U | (3U << 4) | (3U << 8));
    if (nearest_it == samplers.end() || linear_it == samplers.end())
      return;
    const VkDescriptorImageInfo info{nearest_it->second, softDepthImage.view,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    // Linear, clamped: the glass samples it at fractional, refracted places.
    const VkDescriptorImageInfo color{linear_it->second, sceneColorImage.view,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo effects{linear_it->second, effectsColorImage.view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w[3]{};
    for (int i = 0; i < 3; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = softDepthSet;
      w[i].dstBinding = unsigned(i);
      w[i].descriptorCount = 1;
      w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    }
    w[0].pImageInfo = &info;
    w[1].pImageInfo = &color;
    w[2].pImageInfo = &effects;
    f.vkUpdateDescriptorSets(device, 3, w, 0, nullptr);
  }
  // The unlit shader reads set 1, so every unlit draw needs it bound.
  void bind_soft_edge_set() { bind_soft_edge_set_in(cmd); }
  void bind_soft_edge_set_in(VkCommandBuffer commands) {
    if (!softDepthSet || !softDepthImage.view)
      throw std::runtime_error("Soft sprite edges: unlit draw without its depth copy");
    f.vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 1, 1,
                              &softDepthSet, 0, nullptr);
  }
  Image qualitySource;
  Image menuRippleSource;
  unsigned menu_ripple_rw{}, menu_ripple_rh{};
  VkDescriptorPool menuRipplePool{};
  VkDescriptorSet menuRippleSet{};
  VkPipelineLayout menuRippleLayout{};
  VkShaderModule menuRippleVert{}, menuRippleFrag{};
  VkPipeline menuRipplePipeline{};
  VkDescriptorPool qualityPool{};
  VkDescriptorSet qualitySet{};
  VkPipelineLayout qualityLayout{};
  VkPipeline qualityPipeline{}, nightVisibilityPipeline{};
  VkShaderModule qualityVert{}, qualityFrag{}, nightVisibilityFrag{};
  bool quality_world_dirty{};
  // Between begin_gameplay_world and end_gameplay_world, in every lighting mode.
  bool gameplay_world_open_{}, gameplay_world_drawn_{};
  enum class GameplayPhase { implicit, world, hud };
  GameplayPhase gameplay_phase_{GameplayPhase::implicit};
  // Keep reduced targets separate: gameplay_phase_ is gated on the lens flare
  // and also controls FXAA at 100% world scale.
  enum class ReducedWorldPhase { outside, world, after };
  ReducedWorldPhase reduced_world_phase_{ReducedWorldPhase::outside};
  // Render scale (lazy residency on the presenter device): the target images
  // are rw x rh = round(width/height * scale); guest-resolution staging images
  // (colorLo/depthLo) carry uploads and copy-backs through blits. scale_req is
  // set by the provider before a scene; it applies when the target is
  // (re)created.
  Image colorLo, depthLo;
  float scale = 1.f, scale_req = 1.f, scale_x = 1.f;
  bool target_frontend{};
  unsigned rw{}, rh{};
  Tex white, flatNormal;
  std::map<std::uint64_t, Tex> textures;
  std::map<std::uint64_t, VkPipeline> pipelines;
  VkPipelineCache pipelineCache{};
  std::map<unsigned, VkSampler> samplers;
  VkRenderPass renderPass{};
  VkFramebuffer framebuffer{};
  VkDescriptorSetLayout setLayout{};
  VkDescriptorPool descriptorPool{};
  VkPipelineLayout pipelineLayout{}, modelLayout{};
  VkShaderModule vert{}, frag{}, softFrag{}, modelVert{}, worldVert{}, screen2dVert{};
  VkPhysicalDeviceFloatControlsProperties screen_2d_float_controls_{};
  Buffer screen2dBuffer{};
  VkCommandPool commandPool{};
  VkCommandBuffer cmd{};
  VkFence fence{};
  // presentation
  bool presentable{};
  cc_mw3_re::platform::NativeWindowHandle presentWindow{}, presentParent{},
      child{};
  VkSurfaceKHR windowSurface{};
  VkSwapchainKHR swapchain{};
  std::vector<VkImage> swapImages;
  // A render-finished semaphore is reusable only after its own image has been
  // acquired again; a render fence alone does not complete presentation waits.
  std::vector<VkSemaphore> swapRendered;
  VkExtent2D swapExtent{};
  VkFormat swapFormat{VK_FORMAT_UNDEFINED};
  VkSemaphore acquired{};
  VkCommandPool presentPool{};
  VkCommandBuffer presentCmd{};
  VkFence presentFence{};
  Image srcImage;
  unsigned srcWidth{}, srcHeight{};
  Buffer presentUpload;
  // Ours (#1262): the player's performance monitor and its uploaded panel.
  mw34::performance::Monitor performance_monitor_;
  Buffer performanceUpload;
  bool performance_monitor_refused_{};
#if defined(_WIN32)
#include "editor_overlay.inc"
#endif

  // Lazy draws throw this too, so it must stay a std::runtime_error like every
  // other Vulkan failure: callers that report "rendering failed" catch that type.
  // The message is formatted into a fixed buffer first, so the only host
  // allocation during out-of-memory handling is runtime_error's one short copy.
  struct PreloadAllocationFailure : std::runtime_error {
    VkResult result;
    PreloadAllocationFailure(VkResult value, const char *operation)
        : std::runtime_error(format(value, operation).data()), result(value) {}

  private:
    static std::array<char, 160> format(VkResult value, const char *operation) {
      std::array<char, 160> message{};
      std::snprintf(message.data(), message.size(), "Vulkan scene renderer: %s failed (%d)",
                    operation, int(value));
      return message;
    }
  };
  static_assert(std::is_base_of_v<std::runtime_error, PreloadAllocationFailure>,
                "Allocation failures must reach std::runtime_error handlers");
  struct PreloadBudgetFailure : std::exception {};
  struct MemoryAllocation {
    unsigned heap{};
    VkDeviceSize bytes{};
  };
  std::map<VkDeviceMemory, MemoryAllocation> memory_allocations_;
  struct PreloadMemoryBlock {
    unsigned memory_type{};
    bool optimal_image{};
    VkDeviceSize capacity{}, next_offset{};
    std::size_t references{};
  };
  // Linear buffers and optimal images never share blocks, avoiding the
  // bufferImageGranularity aliasing rule. Slices are not reused while any
  // resource in a block is alive; the final release returns the entire block.
  std::map<VkDeviceMemory, PreloadMemoryBlock> preload_memory_blocks_;
  static constexpr VkDeviceSize kPreloadMemoryBlockCap = 64ULL * 1024 * 1024;
  VkDeviceSize preload_memory_block_cap_{kPreloadMemoryBlockCap};
  PFN_vkGetImageMemoryRequirements2 image_memory_requirements2_{};
  PFN_vkGetBufferMemoryRequirements2 buffer_memory_requirements2_{};
  PFN_vkGetPhysicalDeviceMemoryProperties2 memory_properties2_{};
  bool memory_budget_supported_{};
  // #521: once-per-session report state. FrameRenderer hands every Renderer it
  // builds the same session (set_health_session); a Renderer made on its own
  // (checks, tools) uses its own.
  sdlfe::HealthSession own_health_session_;
  sdlfe::HealthSession *health_session_{&own_health_session_};
  // The health line's renderer figures, refreshed by the render thread at most
  // once a second and read by the producer thread.
  mutable std::mutex health_mutex_;
  sdlfe::HealthSnapshot health_snapshot_{};
  std::chrono::steady_clock::time_point health_refreshed_at_{};
  DeviceFaultInfoFn device_fault_info_{};
  bool preload_active_{};
  // Opt-in CPU scopes distinguish producer work, driver allocation, command
  // recording and fence completion; allocation scopes nest inside resource scopes.
  std::uint64_t preload_geometry_nanoseconds_{}, preload_hash_nanoseconds_{};
  std::uint64_t preload_image_nanoseconds_{}, preload_staging_nanoseconds_{};
  std::uint64_t preload_record_nanoseconds_{}, preload_flush_nanoseconds_{};
  std::uint64_t preload_wait_nanoseconds_{}, preload_submit_nanoseconds_{};
  std::uint64_t preload_budget_nanoseconds_{}, preload_allocate_nanoseconds_{};
  bool preload_stopped_{};
  PreloadStopInfo preload_stop_{};
  PreloadFaultInjection preload_fault_{};
  unsigned reserved_target_faults_{};
  HeapReservationLedger pending_heap_reservations_{};
  bool mission_heap_budget_active_{};
  std::uint64_t optional_upload_cap_bytes_{};
  bool zoom_stats_enabled_{};
  std::uint64_t target_allocation_count_{};
  std::uint64_t current_tracked_device_local_bytes_{};
  std::uint64_t peak_tracked_device_local_bytes_{};
  std::uint64_t denied_optional_uploads_{};
  std::uint64_t zoom_open_transitions_{};
  std::uint64_t zoom_close_transitions_{};
  std::uint64_t zoom_target_alloc_growth_{};
  std::uint64_t world_start_target_allocs_{};
  std::uint64_t zoom_session_start_target_allocs_{};
  bool zoom_was_active_{};
  bool zoom_captured_this_frame_{};
  struct TargetFailureRecord {
    bool valid{};
    TargetFaultKind kind{TargetFaultKind::none};
    const char *operation{"none"};
    unsigned width{}, height{};
    unsigned heap{};
    bool heap_known{};
    bool size_known{};
    std::size_t heap_allocs_before{};
    std::uint64_t target_allocs_before{};
    VkDeviceSize required_bytes{};
    VkDeviceSize effective_budget_bytes{};
    VkDeviceSize pending_bytes_before{};
    VkDeviceSize resident_bytes_before{};
    VkResult vk_result{VK_SUCCESS};
  };
  enum class TargetTransactionOutcome {
    none,
    succeeded_after_retry,
    out_of_device_memory,
    failed,
    error,
  };
  static constexpr const char *
  target_transaction_outcome_name(TargetTransactionOutcome outcome) noexcept {
    switch (outcome) {
    case TargetTransactionOutcome::none:
      return "none";
    case TargetTransactionOutcome::succeeded_after_retry:
      return "succeeded_after_retry";
    case TargetTransactionOutcome::out_of_device_memory:
      return "out_of_device_memory";
    case TargetTransactionOutcome::failed:
      return "failed";
    case TargetTransactionOutcome::error:
      return "error";
    }
    return "unknown";
  }
  template <class L = sdlfe::log::Level>
  static constexpr L target_log_warn_level() noexcept {
    if constexpr (requires { L::warn; })
      return L::warn;
    else if constexpr (requires { L::warning; })
      return L::warning;
    else
      return L::error;
  }
  struct TargetAllocLogKey {
    TargetFaultKind kind{TargetFaultKind::none};
    unsigned width{};
    unsigned height{};
    bool operator==(const TargetAllocLogKey &) const = default;
  };
  static constexpr std::size_t kMaxDistinctTargetAllocLogs = 32;
  std::array<TargetAllocLogKey, kMaxDistinctTargetAllocLogs> logged_target_allocs_{};
  TargetFailureRecord last_target_failure_{};
  TargetFailureRecord first_target_failure_{};
  TargetFailureRecord last_target_transaction_record_{};
  TargetTransactionOutcome last_target_transaction_outcome_{TargetTransactionOutcome::none};
  unsigned last_target_transaction_attempts_{};
  std::uint64_t target_failure_count_{};
  std::size_t target_failure_log_count_{};
  std::chrono::steady_clock::time_point target_failure_logged_at_{};
  std::size_t target_alloc_log_count_{};
  TargetFailureRecord make_target_failure_snapshot(TargetFaultKind kind,
                                                   const char *operation,
                                                   unsigned w, unsigned h,
                                                   bool heap_known, unsigned heap,
                                                   bool size_known,
                                                   VkDeviceSize required_bytes) const noexcept {
    TargetFailureRecord rec{};
    rec.valid = kind != TargetFaultKind::none;
    rec.kind = kind;
    rec.operation = operation ? operation : "unknown";
    rec.width = w;
    rec.height = h;
    rec.target_allocs_before = target_allocation_count_;
    rec.size_known = size_known;
    rec.required_bytes = size_known ? required_bytes : 0;
    if (heap_known && heap < memory.memoryHeapCount) {
      rec.heap_known = true;
      rec.heap = heap;
      rec.heap_allocs_before = tracked_heap_allocation_count(heap);
      rec.pending_bytes_before = pending_heap_reservations_.pending_bytes(heap);
      rec.resident_bytes_before = tracked_heap_bytes(heap);
      VkDeviceSize driver_usage = 0, driver_budget = 0;
      const bool has_driver = heap_budget(heap, driver_usage, driver_budget);
      rec.effective_budget_bytes = effective_heap_budget_bytes(
          memory.memoryHeaps[heap].size, driver_budget, has_driver);
    } else {
      rec.heap_known = false;
      rec.heap = 0;
      rec.heap_allocs_before = memory_allocations_.size();
      rec.pending_bytes_before = pending_device_local_bytes();
      rec.resident_bytes_before = current_tracked_device_local_bytes_;
      rec.effective_budget_bytes = 0;
    }
    return rec;
  }
  std::size_t tracked_heap_allocation_count(unsigned heap) const noexcept {
    std::size_t count = 0;
    for (const auto &entry : memory_allocations_)
      if (entry.second.heap == heap)
        ++count;
    return count;
  }
  bool zoom_depth_snapshots_valid() const noexcept {
    const unsigned fallback_idx = reduced_world_active ? 1u : 0u;
    const unsigned main_idx = flare_zoom_ready_ ? zoom_main_depth_target_ : fallback_idx;
    const unsigned pass_idx = flare_zoom_ready_ ? zoom_pass_depth_target_ : fallback_idx;
    const auto &main_snap = zoom_main_depths_[main_idx];
    const auto &pass_snap = zoom_pass_depths_[pass_idx];
    return main_snap.depth.image != VK_NULL_HANDLE &&
           main_snap.depth.view != VK_NULL_HANDLE &&
           main_snap.extent.width > 0 && main_snap.extent.height > 0 &&
           pass_snap.depth.image != VK_NULL_HANDLE &&
           pass_snap.depth.view != VK_NULL_HANDLE &&
           pass_snap.extent.width > 0 && pass_snap.extent.height > 0;
  }
  void log_zoom_vram_stats(const char *event, bool summary = false) const {
    // The one-off total must survive rate limiting of open/close events.
    static sdlfe::log::Site transitions{__FILE__, __LINE__};
    if (!zoom_stats_enabled_ || (!summary && !sdlfe::log::count(transitions)))
      return;
    sdlfe::log::line(sdlfe::log::Level::info,
            "[ZOOM_VRAM_STATS] event=%s cap_mib=%llu target_allocs=%llu "
            "live_allocs=%zu zoom_opens=%llu zoom_closes=%llu "
            "zoom_alloc_growth=%llu zoom_unchanged=%u depth_valid=%u "
            "tracked_bytes=%llu peak_tracked_bytes=%llu "
            "denied_optional=%llu target_failures=%llu\n",
            event,
            (unsigned long long)(optional_upload_cap_bytes_ / (1024ULL * 1024ULL)),
            (unsigned long long)target_allocation_count_,
            memory_allocations_.size(),
            (unsigned long long)zoom_open_transitions_,
            (unsigned long long)zoom_close_transitions_,
            (unsigned long long)zoom_target_alloc_growth_,
            zoom_target_alloc_growth_ == 0ULL ? 1u : 0u,
            zoom_depth_snapshots_valid() ? 1u : 0u,
            (unsigned long long)current_tracked_device_local_bytes_,
            (unsigned long long)peak_tracked_device_local_bytes_,
            (unsigned long long)denied_optional_uploads_,
            (unsigned long long)target_failure_count_);
  }
  void log_target_allocation(TargetFaultKind fault_kind, unsigned w, unsigned h,
                             VkDeviceSize required_bytes, unsigned heap,
                             VkDeviceSize effective_budget) noexcept {
    if (fault_kind == TargetFaultKind::none)
      return;
    const TargetAllocLogKey key{fault_kind, w, h};
    for (std::size_t i = 0; i < target_alloc_log_count_; ++i) {
      if (logged_target_allocs_[i] == key)
        return;
    }
    if (target_alloc_log_count_ >= kMaxDistinctTargetAllocLogs)
      return;
    logged_target_allocs_[target_alloc_log_count_++] = key;
    sdlfe::log::line(sdlfe::log::Level::info,
                     "Target allocation: kind=%s extent=%ux%u required=%llu heap=%u "
                     "budget=%llu resident=%llu pending=%llu heap_allocs=%zu "
                     "target_allocs=%llu skipped_optional=%llu\n",
                     target_fault_kind_name(fault_kind), w, h,
                     (unsigned long long)required_bytes, heap,
                     (unsigned long long)effective_budget,
                     (unsigned long long)tracked_heap_bytes(heap),
                     (unsigned long long)pending_heap_reservations_.pending_bytes(heap),
                     tracked_heap_allocation_count(heap),
                     (unsigned long long)target_allocation_count_,
                     (unsigned long long)denied_optional_uploads_);
  }
  void log_target_transaction_outcome(const char *type, unsigned req_w, unsigned req_h,
                                      unsigned attempts, TargetTransactionOutcome outcome,
                                      const TargetFailureRecord &rec) noexcept {
    last_target_transaction_outcome_ = outcome;
    last_target_transaction_attempts_ = attempts;
    last_target_transaction_record_ = rec;
    const auto now = std::chrono::steady_clock::now();
    const bool logged_before = target_failure_log_count_ > 0;
    if (logged_before && now - target_failure_logged_at_ < std::chrono::minutes(1))
      return;
    target_failure_logged_at_ = now;
    ++target_failure_log_count_;
    char heap_buf[24]{};
    char budget_buf[32]{};
    char required_buf[32]{};
    if (rec.heap_known) {
      std::snprintf(heap_buf, sizeof(heap_buf), "%u", rec.heap);
      std::snprintf(budget_buf, sizeof(budget_buf), "%llu",
                    (unsigned long long)rec.effective_budget_bytes);
    } else {
      std::snprintf(heap_buf, sizeof(heap_buf), "unknown");
      std::snprintf(budget_buf, sizeof(budget_buf), "unknown");
    }
    if (rec.size_known) {
      std::snprintf(required_buf, sizeof(required_buf), "%llu",
                    (unsigned long long)rec.required_bytes);
    } else {
      std::snprintf(required_buf, sizeof(required_buf), "unknown");
    }
    const auto level = outcome == TargetTransactionOutcome::succeeded_after_retry
                           ? sdlfe::log::Level::info
                           : target_log_warn_level();
    sdlfe::log::line(
        level,
        "Target transaction: type=%s extent=%ux%u outcome=%s attempts=%u "
        "failed_resource=%s failed_op=%s failed_extent=%ux%u vk_result=%d "
        "heap=%s budget=%s required=%s resident=%llu pending=%llu "
        "heap_allocs=%zu target_allocs=%llu skipped_optional=%llu "
        "total_failures=%llu first_resource=%s first_op=%s first_extent=%ux%u\n",
        type, req_w, req_h, target_transaction_outcome_name(outcome), attempts,
        target_fault_kind_name(rec.kind), rec.operation ? rec.operation : "unknown",
        rec.width, rec.height, int(rec.vk_result), heap_buf, budget_buf, required_buf,
        (unsigned long long)rec.resident_bytes_before,
        (unsigned long long)rec.pending_bytes_before, rec.heap_allocs_before,
        (unsigned long long)rec.target_allocs_before,
        (unsigned long long)denied_optional_uploads_,
        (unsigned long long)target_failure_count_,
        target_fault_kind_name(first_target_failure_.kind),
        first_target_failure_.operation ? first_target_failure_.operation : "unknown",
        first_target_failure_.width, first_target_failure_.height);
  }
  void create_target_framebuffer(const VkFramebufferCreateInfo &info,
                                 VkFramebuffer &out, const char *what) {
    try {
      if (preload_fault_.fail_target_kind == TargetFaultKind::framebuffer &&
          take_play_fault(preload_fault_.fail_next_target_allocations)) {
        check_allocation(static_cast<VkResult>(preload_fault_.injected_result), what);
      }
      VkFramebuffer fb{};
      check_allocation(f.vkCreateFramebuffer(device, &info, nullptr, &fb), what);
      out = fb;
    } catch (const PreloadAllocationFailure &failure) {
      last_target_failure_ = make_target_failure_snapshot(
          TargetFaultKind::framebuffer, what, info.width, info.height,
          false, 0, false, 0);
      last_target_failure_.vk_result = failure.result;
      throw;
    }
  }
  std::size_t preload_allocation_attempts_{}, preload_allocation_successes_{};
  struct PendingPreloadTexture {
    std::uint64_t key{}, hash{}, source_rgb565_hash{}, source_rgba8_hash{};
    unsigned width{}, height{};
  };
  static constexpr VkDeviceSize kPreloadBatchCap = 64ULL * 1024 * 1024;
  VkDeviceSize preload_batch_cap_{kPreloadBatchCap};
  VkDeviceSize preload_batch_bytes_{}, preload_texture_bytes_{}, preload_peak_bytes_{};
  bool preload_batch_recording_{}, preload_batch_inflight_{};
  std::vector<PendingPreloadTexture> pending_preload_textures_;
  std::vector<std::uint64_t> pending_preload_models_;
  std::size_t preload_batch_submissions_{}, preload_peak_pending_{};

  void require_preload() const {
    if (!preload_active_)
      throw std::runtime_error("Vulkan scene renderer: upload outside preload phase");
  }
  bool pending_model(std::uint64_t key) const {
    return std::find(pending_preload_models_.begin(), pending_preload_models_.end(), key) !=
           pending_preload_models_.end();
  }
  bool admit_preload_bytes(VkDeviceSize bytes) {
    if (bytes > preload_batch_cap_) {
      // Oversized optional uploads keep their lazy draw path. Record why the
      // warmup stopped instead of reporting it as a failed allocation.
      stop_preload_oversized(bytes);
      return false;
    }
    if (bytes > preload_batch_cap_ - preload_batch_bytes_)
      flush_preload();
    return true;
  }
  void begin_preload_batch() {
    if (preload_batch_recording_)
      return;
    settle();
    preload_trace_handle_ =
        vk_trace_.begin_record(trace::Stream::Scene, trace::SubmissionKind::AuxPreload);
    try {
      check(f.vkResetCommandPool(device, commandPool, 0), "reset preload command pool");
      VkCommandBufferBeginInfo begin_info{};
      begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      check(f.vkBeginCommandBuffer(cmd, &begin_info), "begin preload batch");
      vk_trace_.on_cmd_began(preload_trace_handle_, cmd);
      preload_batch_recording_ = true;
    } catch (...) {
      vk_trace_.abandon_record(preload_trace_handle_);
      throw;
    }
  }
  void account_preload_bytes(VkDeviceSize bytes) noexcept {
    preload_batch_bytes_ += bytes;
    preload_peak_bytes_ = std::max(preload_peak_bytes_, preload_batch_bytes_);
    preload_peak_pending_ = std::max(preload_peak_pending_, preload_pending_count());
  }
  void complete_preload_batch() noexcept {
    // Called only after the actual submitted batch fence has completed.
    for (const auto &pending : pending_preload_textures_) {
      auto &texture = textures.find(pending.key)->second;
      texture.hash = pending.hash;
      texture.source_rgb565_hash = pending.source_rgb565_hash;
      texture.source_rgba8_hash = pending.source_rgba8_hash;
      texture.valid = true;
      mip_levels_uploaded += texture.levels - 1;
      ++uploads;
    }
    for (const auto key : pending_preload_models_) {
      auto &buffer = model_buffers.find(key)->second;
      buffer.uploaded = true;
      ++model_uploads;
      model_uploaded_bytes += buffer.local.size;
      // Immutable geometry never uploads again after this fence. Release its
      // temporary mapped copies so staging cannot accumulate across batches.
      destroy_buffer(buffer.staging);
      destroy_buffer(buffer.index_staging);
    }
    pending_preload_textures_.clear();
    pending_preload_models_.clear();
    preload_batch_inflight_ = false;
    preload_batch_bytes_ = preload_texture_bytes_ = 0;
  }


  VkDeviceSize tracked_heap_bytes(unsigned heap) const {
    VkDeviceSize bytes = 0;
    for (const auto &entry : memory_allocations_)
      if (entry.second.heap == heap)
        bytes += entry.second.bytes;
    return bytes;
  }
  // The driver's current usage and budget for one heap (VK_EXT_memory_budget).
  // Returns false when the extension is unavailable; the budget then shrinks and
  // grows with other programs' use of the same GPU.
  bool heap_budget(unsigned heap, VkDeviceSize &usage, VkDeviceSize &budget) const {
    if (!memory_budget_supported_ || !memory_properties2_)
      return false;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budgets{};
    budgets.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    properties.pNext = &budgets;
    memory_properties2_(gpu, &properties);
    usage = budgets.heapUsage[heap];
    budget = budgets.heapBudget[heap];
    return true;
  }
  // One log line with the figures that explain a play-time allocation failure
  // (#496): crash reports carry the log, so the next report shows whether the
  // game's own use or something else filled the card.
  void log_video_memory_full(const char *kind, VkDeviceSize bytes) {
    ++memory_pressure.recoveries;
    const auto now = std::chrono::steady_clock::now();
    const bool logged_before = video_memory_full_log_count_ > 0;
    if (logged_before && now - video_memory_full_logged_at_ < std::chrono::minutes(1))
      return;
    video_memory_full_logged_at_ = now;
    ++video_memory_full_log_count_;
    constexpr double mib = 1024.0 * 1024.0;
    for (unsigned heap = 0; heap < memory.memoryHeapCount; ++heap) {
      if (!(memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT))
        continue;
      VkDeviceSize driver_usage = 0, driver_budget = 0;
      if (heap_budget(heap, driver_usage, driver_budget))
        MW3_LOG(W,
                     "mw3: video memory full: %s %llu bytes; game %.0f MiB in %zu allocations "
                     "(heap_allocs=%zu target_allocs=%llu pending=%llu skipped_optional=%llu cap_mib=%llu); "
                     "driver usage %.0f of budget %.0f MiB (heap %u)\n",
                     kind, (unsigned long long)bytes, tracked_heap_bytes(heap) / mib,
                     memory_allocations_.size(), tracked_heap_allocation_count(heap),
                     (unsigned long long)target_allocation_count_,
                     (unsigned long long)pending_heap_reservations_.pending_bytes(heap),
                     (unsigned long long)denied_optional_uploads_,
                     (unsigned long long)(optional_upload_cap_bytes_ / (1024ULL * 1024ULL)),
                     driver_usage / mib, driver_budget / mib, heap);
      else
        MW3_LOG(W,
                     "mw3: video memory full: %s %llu bytes; game %.0f MiB in %zu allocations "
                     "(heap_allocs=%zu target_allocs=%llu pending=%llu skipped_optional=%llu cap_mib=%llu); "
                     "driver figures unavailable (heap %u)\n",
                     kind, (unsigned long long)bytes, tracked_heap_bytes(heap) / mib,
                     memory_allocations_.size(), tracked_heap_allocation_count(heap),
                     (unsigned long long)target_allocation_count_,
                     (unsigned long long)pending_heap_reservations_.pending_bytes(heap),
                     (unsigned long long)denied_optional_uploads_,
                     (unsigned long long)(optional_upload_cap_bytes_ / (1024ULL * 1024ULL)),
                     heap);
    }
  }
  // A play-time allocation that didn't fit (#496, #521): the existing log line,
  // then once per session the per-heap table, and a health event the launcher
  // reads. Both failure paths call this one function so they can't drift apart.
  void note_allocation_failure(const char *kind, VkDeviceSize bytes) {
    log_video_memory_full(kind, bytes);
    if (!health_session_->memory_table_printed.exchange(true)) {
      print_memory_table(stdout, memory_report());  // facts beside the warning: level I
      ++health_session_->memory_table_log_count;
    }
    const double now = sdlfe::process_seconds();
    if (health_session_->limiter.allow(sdlfe::HealthEvent::alloc_failed, now)) {
      MW3_LOG(W, "%s\n", sdlfe::format_alloc_failed_event(kind, bytes, now).c_str());
      std::fflush(stdout);
    }
  }
  // The setup facts the launcher puts in a report's header (#521), on stdout,
  // once per session: every mission start builds a new Renderer and runs init().
  void print_renderer_header_once() {
    if (health_session_->renderer_header_printed.exchange(true))
      return;
    VkPhysicalDeviceProperties properties{};
    f.vkGetPhysicalDeviceProperties(gpu, &properties);
    sdlfe::print_lines(stdout, sdlfe::renderer_header_lines(properties.deviceName, properties.apiVersion,
                                                            properties.vendorID, properties.driverVersion,
                                                            memory_report()));
  }
  // #521 device fault report. check() is static and is where every VkResult
  // passes, so the renderer to report from is registered here: set when its
  // device is made, cleared (only if still its own) at shutdown. With several
  // live devices it names the newest, which is exact with the game's one.
  static std::atomic<Renderer *> &fault_owner() {
    static std::atomic<Renderer *> owner{nullptr};
    return owner;
  }
  static std::atomic<bool> &fault_reported() {
    static std::atomic<bool> reported{false};
    return reported;
  }
  // Prints the driver's fault report once per process, on the first lost device.
  // With no registered device (a lost device during vkCreateDevice, or after
  // shutdown) there is nothing to ask, and the once flag stays free for a
  // later real loss.
  static void report_device_fault_once() noexcept {
    Renderer *owner = fault_owner().load();
    if (!owner || !owner->device || fault_reported().exchange(true))
      return;
    sdlfe::log::line(sdlfe::log::Level::error, "mw3: graphics device lost; the driver's fault report follows\n");
    print_device_fault(stderr, owner->device, owner->device_fault_info_);
  }
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
  VkPhysicalDeviceFaultFeaturesEXT device_fault_features_{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
  // True when the device reports VK_EXT_device_fault's deviceFault feature.
  bool device_fault_supported(PFN_vkGetInstanceProcAddr get) {
    auto features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        get(instance, "vkGetPhysicalDeviceFeatures2"));
    if (!features2)
      features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
          get(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    if (!features2)
      return false;
    VkPhysicalDeviceFaultFeaturesEXT fault{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &fault;
    features2(gpu, &features);
    device_fault_features_.deviceFault = fault.deviceFault;
    device_fault_features_.deviceFaultVendorBinary = VK_FALSE;
    return fault.deviceFault == VK_TRUE;
  }
#endif
  // Called by the render thread as each frame renders: copies the heap figures
  // and memory trouble counts for the health line, at most once a second.
  void refresh_health_snapshot() {
    hang_gpu_if_due();
    const auto now = std::chrono::steady_clock::now();
    if (now - health_refreshed_at_ < std::chrono::seconds(1))
      return;
    health_refreshed_at_ = now;
    sdlfe::HealthSnapshot snapshot;
    for (const auto &heap : memory_report()) {
      if (snapshot.heap_count == snapshot.heaps.size())
        break;
      snapshot.heaps[snapshot.heap_count++] = heap;
    }
    if (bridge_config.test_vram_budget_mb)  // test switch: a small budget a normal mission crosses
      for (std::size_t i = 0; i < snapshot.heap_count; ++i)
        if (snapshot.heaps[i].device_local) {
          snapshot.heaps[i].budget_bytes = std::uint64_t(bridge_config.test_vram_budget_mb) * 1024 * 1024;
          snapshot.heaps[i].driver_figures = true;
        }
    snapshot.mem_recoveries = memory_pressure.recoveries;
    snapshot.models_skipped = memory_pressure.model_omissions;
    snapshot.textures_swapped = memory_pressure.texture_substitutions;
    snapshot.preload_stops = memory_pressure.preload_stops;
    std::lock_guard lock(health_mutex_);
    health_snapshot_ = snapshot;
  }
  // Frees model buffers no frame has used for min_age_frames, once the GPU is
  // done with them. Their ModelGeometry keeps vertices and indices in system
  // memory, so a freed model uploads again the next time it is drawn.
  void free_unused_model_buffers(std::uint64_t min_age_frames) {
    settle();
    std::vector<std::uint64_t> old_keys;
    for (const auto &[key, buffer] : model_buffers) {
      const bool old_enough = render_frame_ - buffer.last_used_frame > min_age_frames;
      const bool held_by_preload =
          std::find(pending_preload_models_.begin(), pending_preload_models_.end(), key) !=
          pending_preload_models_.end();
      if (old_enough && !held_by_preload)
        old_keys.push_back(key);
    }
    // As for textures: a shared preload block goes back to the card only when
    // its last buffer is released, so free a model only if every block its
    // buffers sit in holds nothing but old models' buffers.
    auto pooled_buffers = [](ModelBuffer &model) {
      return std::array<Buffer *, 4>{&model.local, &model.staging, &model.indices,
                                     &model.index_staging};
    };
    std::map<VkDeviceMemory, std::size_t> old_in_block;
    for (const auto key : old_keys)
      for (const Buffer *buffer : pooled_buffers(model_buffers.at(key)))
        if (buffer->memory && preload_memory_blocks_.count(buffer->memory))
          ++old_in_block[buffer->memory];
    // Decide every key before freeing any: each free lowers its block's count.
    std::vector<std::uint64_t> freeable_keys;
    for (const auto key : old_keys) {
      bool whole_blocks_old = true;
      for (const Buffer *buffer : pooled_buffers(model_buffers.at(key))) {
        const auto block = buffer->memory ? preload_memory_blocks_.find(buffer->memory)
                                          : preload_memory_blocks_.end();
        if (block != preload_memory_blocks_.end() &&
            old_in_block[block->first] != block->second.references)
          whole_blocks_old = false;
      }
      if (whole_blocks_old)
        freeable_keys.push_back(key);
    }
    for (const auto key : freeable_keys)
      discard_model_buffer(key);
  }
  // The model's GPU buffer for this frame, or nullptr when video memory stays
  // full. #496: a player's game ended when a model's buffer did not fit during
  // play. Now old model buffers are freed and the allocation retried once; if it
  // still fails, the model is left out of this frame (draw and sun shadow) and
  // tried again on the next one.
  // Ours (#1011): cuts a terrain shadow source into tiles once its mesh
  // matches the world, frees them once it stops matching, and says whether it
  // casts now. Tiles are 40 m on the ground and stay under the 65535 vertices
  // the unindexed shadow draw allows. Their buffers are keyed apart from the
  // geometry cache's hashes, by cut generation, source and tile.
  // About 30 MB of caster vertices: a millisecond or two of copying.
  static constexpr std::size_t kTerrainShadowCornersPerFrame = 1'000'000;
  // Makes a terrain source's casters when its mesh matches the world and
  // `corner_budget` allows (always for the first mesh of a frame), and frees
  // them when it no longer matches. True while the source has casters.
  bool refresh_terrain_shadow_source(TerrainShadowSource &source, std::size_t source_index,
                                     std::size_t &corner_budget) {
    const bool matched = source.slot && source.slot->matched.load(std::memory_order_acquire);
    // The game thread may release the mesh (another operation loaded) just
    // after this test; the shared pointer keeps it alive while it is used.
    const auto mesh = matched ? source.slot->mesh() : nullptr;
    if (!mesh) {
      if (source.built) {
        source.tiles = {};
        source.built = false;
      }
      return false;
    }
    if (source.built && source.built_from.lock() == mesh)
      return true;
    std::size_t corners = 0;
    for (const auto &piece : mesh->shadow_tiles)
      corners += piece.corners.size();
    if (corners > corner_budget && corner_budget < kTerrainShadowCornersPerFrame)
      return false; // next frame
    corner_budget -= std::min(corner_budget, corners);
    source.tiles.clear();
    source.built = false;
    constexpr std::uint64_t kTerrainShadowKeys = 0xC1D0'0000'0000'0000ull;
    const auto &pieces = mesh->shadow_tiles;
    // Keys hold the generation in bits 40-47 (it wraps after 256 reloads of
    // one world, long after the earlier buffers have been freed), the source
    // in bits 16-39 and the piece in bits 0-15. One terrain model spans a few
    // hundred tiles at most; a mesh beyond the key range casts no terrain
    // shadow rather than share another's buffers (it counts as made, with no
    // casters, so it is not tried again every frame).
    constexpr std::size_t kMaxPieces = 1u << 16;
    constexpr std::uint64_t kMaxSources = std::uint64_t(1) << 24;
    const bool in_key_range = pieces.size() <= kMaxPieces && source_index < kMaxSources;
    source.built = true;
    source.built_from = mesh;
    const std::uint64_t generation = source.generation++ & 0xff;
    if (!in_key_range)
      return true;
    source.tiles.reserve(pieces.size());
    for (std::size_t piece_index = 0; piece_index < pieces.size(); ++piece_index) {
      const auto &piece = pieces[piece_index];
      TerrainShadowCaster caster;
      caster.geometry.key = kTerrainShadowKeys | (generation << 40) |
                            (std::uint64_t(source_index) << 16) | piece_index;
      caster.geometry.hash = caster.geometry.key;
      caster.world = {1, 0, 0, piece.centre[0], 0, 1, 0, piece.centre[1],
                      0, 0, 1, piece.centre[2]};
      caster.radius = piece.radius;
      caster.geometry.vertices.reserve(piece.corners.size());
      for (const std::uint32_t position : piece.corners) {
        const float *corner = &mesh->positions[3 * std::size_t(position)];
        // Offsets in double, then rounded once, as the tiles were cut before.
        const auto offset = [&](int axis) {
          return float(double(corner[axis]) - double(piece.centre[axis]));
        };
        caster.geometry.vertices.push_back({offset(0), offset(1), offset(2), 0, 1, 0, 0, 0});
      }
      source.tiles.push_back(std::move(caster));
    }
    return true;
  }
  ModelBuffer *model_buffer_or_skip(const ModelGeometry &g) {
    const auto retry = model_retry_at_.find(g.key);
    if (retry != model_retry_at_.end()) {
      // A model already resident again (a mission preload) needs no back-off.
      if (render_frame_ < retry->second && !model_buffers.count(g.key)) {
        ++memory_pressure.model_omissions;
        return nullptr;
      }
      model_retry_at_.erase(retry);
    }
    try {
      ModelBuffer &b = model_buffer(g);
      b.last_used_frame = render_frame_;
      return &b;
    } catch (const PreloadAllocationFailure &) {
      // Only render() gets here, and it refuses to run during a preload.
    }
    const VkDeviceSize model_bytes =
        VkDeviceSize(g.vertices.size()) * sizeof(ModelVertex) +
        VkDeviceSize(g.indices.size()) * sizeof(std::uint32_t) +
        VkDeviceSize(g.bone_indices.size()) * sizeof(std::uint32_t);
    note_allocation_failure("model", model_bytes);
    free_unused_resources();
    try {
      ModelBuffer &b = model_buffer(g);
      b.last_used_frame = render_frame_;
      return &b;
    } catch (const PreloadAllocationFailure &) {
      // model_buffer's own catch has already discarded the half-made buffer.
      ++memory_pressure.model_omissions;
      model_retry_at_[g.key] = render_frame_ + kRetryAfterFrames;
      return nullptr;
    }
  }
  // Frees textures no frame has used for min_age_frames, once the GPU is done
  // with them. The frontend keeps every texture's pixels, so a freed texture is
  // uploaded again when a later frame brings them (see textures_awaiting_pixels_).
  // Textures in a shared preload memory block return memory only once the whole
  // block is free.
  void free_unused_textures(std::uint64_t min_age_frames) {
    settle();
    std::vector<std::uint64_t> old_keys;
    // Old textures per shared preload block. A block goes back to the card only
    // when its last image is released, so freeing part of one returns nothing
    // and only makes those textures upload again into new memory of their own.
    std::map<VkDeviceMemory, std::size_t> old_in_block;
    for (const auto &[key, texture] : textures) {
      const bool old_enough = render_frame_ - texture.last_used_frame > min_age_frames;
      const bool held_by_preload =
          std::any_of(pending_preload_textures_.begin(), pending_preload_textures_.end(),
                      [key = key](const PendingPreloadTexture &p) { return p.key == key; });
      // Protected key excluded from eviction to ensure whole-block reclaim logic.
      if (!old_enough || held_by_preload || hud_protected(key)) {
          continue;
      }
      old_keys.push_back(key);
      if (preload_memory_blocks_.count(texture.memory))
        ++old_in_block[texture.memory];
    }
    // Decide every key before freeing any: each free lowers its block's count.
    std::vector<std::uint64_t> freeable_keys;
    for (const auto key : old_keys) {
      const auto block = preload_memory_blocks_.find(textures.at(key).memory);
      const bool whole_block_old =
          block == preload_memory_blocks_.end() ||
          old_in_block[block->first] == block->second.references;
      if (whole_block_old)
        freeable_keys.push_back(key);
    }
    for (const auto key : freeable_keys)
      forget_texture(key);
  }
  // Destroys and erases a texture during play and waits for its pixels again.
  // Retained fixture shadow casters keep a Tex pointer across frames, even
  // while culled, so those using it go too; they are rebuilt when next drawn.
  void forget_texture(std::uint64_t key) {
    Tex &texture = textures.at(key);
    for (auto it = fixtureCasters.begin(); it != fixtureCasters.end();) {
      if (it->second.texture == &texture) {
        fixture_atlas_touch();
        // This frame's caster list points into the map too.
        fixtureFrameCasters.erase(std::remove(fixtureFrameCasters.begin(),
                                              fixtureFrameCasters.end(), &it->second),
                                  fixtureFrameCasters.end());
        it = fixtureCasters.erase(it);
      } else
        ++it;
    }
    destroy(texture);
    textures.erase(key);
    mark_texture_awaiting_pixels(key);
  }
  // Records that a texture's GPU copy is gone and tells the frontend, which
  // drops its upload receipt so the next frame that draws it sends its pixels.
  void mark_texture_awaiting_pixels(std::uint64_t key) {
    textures_awaiting_pixels_.insert(key);
    std::lock_guard lock(freed_texture_mutex_);
    freed_texture_keys_.push_back(key);
    freed_textures_waiting_.store(true, std::memory_order_release);
  }
  void free_unused_resources() {
    // Nothing becomes old enough again within the same frame.
    if (freed_at_frame_ == render_frame_)
      return;
    freed_at_frame_ = render_frame_;
    free_unused_model_buffers(kFreeAgeFrames);
    free_unused_textures(kFreeAgeFrames);
  }
  // Widens a 16-bit TexFormat payload into RGBA8 staging. Preload and play both
  // stage through this one table copy (texture_staging.hpp), so the two paths
  // can't disagree about a texel.
  static void stage_16bit(unsigned char *destination, const TextureRef &texture_ref) {
    unsigned staging_format = 2; // argb4444
    if (texture_ref.format == TexFormat::rgb565)
      staging_format = 0;
    else if (texture_ref.format == TexFormat::argb1555)
      staging_format = 1;
    mw34::texture_staging::copy(destination, texture_ref.pixels.data(),
                                texture_ref.pixels.size(), staging_format);
  }
  // Creates a texture's image during play; false when video memory stays full.
  // #496: a player's game ended when a texture did not fit during play. Now the
  // figures are logged, old models and textures are freed and creation is tried
  // once more; if that fails too, the cache entry is erased, the texture draws
  // white this frame and is uploaded once a frame brings its pixels again.
  bool create_play_texture(Tex &c, const TextureRef &t, mw34::texture_staging::Pack16 pack) {
    auto create_once = [&] {
      if (take_play_fault(preload_fault_.fail_next_play_texture_allocations))
        check_allocation(static_cast<VkResult>(preload_fault_.injected_result), "image memory");
      create(c, t.width, t.height, t.source, pack);
    };
    try {
      create_once();
      return true;
    } catch (const PreloadAllocationFailure &) {
      destroy(c);
      // destroy() clears the age; keep this frame's texture out of the freeing below.
      c.last_used_frame = render_frame_;
    }
    note_allocation_failure("texture base level",
                            mw34::texture_staging::staged_bytes(t.width, t.height, pack));
    free_unused_resources();
    try {
      create_once();
      return true;
    } catch (const PreloadAllocationFailure &) {
      forget_texture(t.key);
      texture_retry_at_[t.key] = render_frame_ + kRetryAfterFrames;
      return false;
    }
  }
  // Stamps every model and texture this frame uses before anything is freed,
  // so a video memory failure mid-frame never frees what the frame draws.
  void mark_used_this_frame(const Scene &s) {
    auto stamp_model = [&](const ModelGeometry *geometry) {
      if (!geometry)
        return;
      const auto found = model_buffers.find(geometry->key);
      if (found != model_buffers.end())
        found->second.last_used_frame = render_frame_;
    };
    for (const auto &d : s.draws)
      if (d.model)
        stamp_model(d.model->geometry.get());
    for (const auto &geometry : s.model_warmup)
      stamp_model(geometry.get());
    for (const auto &t : s.textures) {
      const auto found = textures.find(t.key);
      if (found != textures.end())
        found->second.last_used_frame = render_frame_;
    }
  }
  // Parallax checks each draw's height image against its real albedo and
  // normal textures, which a white stand-in isn't. Such a draw renders without
  // parallax for this frame. The scene is this frame's own packet.
  static void drop_height_on_stand_ins(Scene &s, const std::vector<bool> &stand_in_slots) {
    if (std::find(stand_in_slots.begin(), stand_in_slots.end(), true) == stand_in_slots.end())
      return;
    auto stand_in = [&](int slot) {
      return slot >= 0 && size_t(slot) < stand_in_slots.size() && stand_in_slots[size_t(slot)];
    };
    for (auto &d : s.draws)
      if (d.height_binding && (stand_in(d.texture) || stand_in(d.normal_texture)))
        d.height_binding.reset();
  }
  // True for a model draw whose buffer model_buffer_or_skip left out this frame.
  bool model_skipped_this_frame(const Draw &d) const {
    return d.model && d.model->geometry &&
           model_buffers.find(d.model->geometry->key) == model_buffers.end();
  }
  VkResult allocate_memory(VkDevice selected_device, const VkMemoryAllocateInfo *info,
                           const VkAllocationCallbacks *callbacks, VkDeviceMemory *output,
                           PFN_vkAllocateMemory allocator = nullptr,
                           bool optional_upload = false) {
    const unsigned heap = memory.memoryTypes[info->memoryTypeIndex].heapIndex;
    const bool device_local =
        (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
    const VkDeviceSize tracked = tracked_heap_bytes(heap);
    if (preload_active_) {
      ++preload_allocation_attempts_;
      VkDeviceSize driver_usage = 0, driver_budget = 0;
      bool driver_figures = false;
      {
        mw34::timing::ScopedDuration budget_timer(
            gpu_resource_timing_.enabled ? &preload_budget_nanoseconds_ : nullptr);
        driver_figures = heap_budget(heap, driver_usage, driver_budget);
      }
      // The driver estimate can lag a burst of allocations. Our exact ledger
      // provides a conservative lower bound until the next driver update.
      VkDeviceSize budget = effective_heap_budget_bytes(
          memory.memoryHeaps[heap].size, driver_budget, driver_figures);
      VkDeviceSize usage = conservative_heap_usage_bytes(
          tracked, driver_usage, driver_figures);
      if (preload_fault_.override_budget) {
        budget = preload_fault_.synthetic_heap_budget_bytes;
        usage = saturating_add_bytes(preload_fault_.synthetic_base_usage_bytes, tracked);
      }
      if (device_local)
        usage = saturating_add_bytes(usage, pending_heap_reservations_.pending_bytes(heap));
      const auto decision = evaluate_preload_budget(budget, usage, info->allocationSize);
      preload_stop_ = {PreloadStopReason::none, VK_SUCCESS, heap, info->allocationSize,
                       usage, budget, decision.headroom_bytes, tracked};
      if (device_local && !decision.admitted) {
        ++denied_optional_uploads_;
        preload_stop_.reason = PreloadStopReason::budget_denied;
        throw PreloadBudgetFailure{};
      }
      if (optional_upload && device_local &&
          !optional_upload_fits_cap(optional_upload_cap_bytes_, tracked,
                                    pending_heap_reservations_.pending_bytes(heap),
                                    info->allocationSize)) {
        const VkDeviceSize pending = pending_heap_reservations_.pending_bytes(heap);
        ++denied_optional_uploads_;
        preload_stop_ = {PreloadStopReason::budget_denied, VK_SUCCESS, heap,
                         info->allocationSize, saturating_add_bytes(tracked, pending),
                         optional_upload_cap_bytes_, 0ULL, tracked};
        throw PreloadBudgetFailure{};
      }
      if (preload_fault_.fail_on_allocation_attempt == preload_allocation_attempts_)
        return static_cast<VkResult>(preload_fault_.injected_result);
    } else if (optional_upload && device_local) {
      if (mission_heap_budget_active_) {
        VkDeviceSize driver_usage = 0, driver_budget = 0;
        const bool driver_figures = heap_budget(heap, driver_usage, driver_budget);
        if (!pending_heap_reservations_.fits_budget(
                heap, memory.memoryHeaps[heap].size, tracked, driver_usage,
                driver_budget, driver_figures, info->allocationSize)) {
          ++denied_optional_uploads_;
          return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
      }
      if (!optional_upload_fits_cap(optional_upload_cap_bytes_, tracked,
                                    pending_heap_reservations_.pending_bytes(heap),
                                    info->allocationSize)) {
        ++denied_optional_uploads_;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
    }
    VkDeviceMemory allocation{};
    VkResult result;
    {
      mw34::timing::ScopedDuration allocation_timer(
          preload_active_ && gpu_resource_timing_.enabled ? &preload_allocate_nanoseconds_ : nullptr);
      result = (allocator ? allocator : f.vkAllocateMemory)(
          selected_device, info, callbacks, &allocation);
    }
    if (result != VK_SUCCESS)
      return result;
    try {
      memory_allocations_.emplace(allocation, MemoryAllocation{heap, info->allocationSize});
      if (device_local) {
        current_tracked_device_local_bytes_ += info->allocationSize;
        peak_tracked_device_local_bytes_ =
            std::max(peak_tracked_device_local_bytes_, current_tracked_device_local_bytes_);
      }
    } catch (...) {
      f.vkFreeMemory(selected_device, allocation, callbacks);
      throw;
    }
    *output = allocation;
    if (preload_active_)
      ++preload_allocation_successes_;
    return result;
  }
  void release_memory(VkDevice selected_device, VkDeviceMemory allocation,
                      const VkAllocationCallbacks *callbacks,
                      PFN_vkFreeMemory releaser = nullptr) noexcept {
    const auto pooled = preload_memory_blocks_.find(allocation);
    if (pooled != preload_memory_blocks_.end()) {
      if (--pooled->second.references)
        return;
      preload_memory_blocks_.erase(pooled);
    }
    const auto alloc = memory_allocations_.find(allocation);
    if (alloc != memory_allocations_.end()) {
      if (memory.memoryHeaps[alloc->second.heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        current_tracked_device_local_bytes_ -= alloc->second.bytes;
      memory_allocations_.erase(alloc);
    }
    (releaser ? releaser : f.vkFreeMemory)(selected_device, allocation, callbacks);
  }
  void allocate_preload_resource(const VkMemoryRequirements &requirements,
                                 unsigned memory_type, VkImage image_handle,
                                 VkBuffer buffer_handle, VkDeviceMemory &allocation,
                                 VkDeviceSize &offset, bool optional_upload = true) {
    VkMemoryDedicatedRequirements dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
    bool requirements_available = false;
    if (image_handle && image_memory_requirements2_) {
      VkImageMemoryRequirementsInfo2 info{};
      info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
      info.image = image_handle;
      VkMemoryRequirements2 result{};
      result.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
      result.pNext = &dedicated;
      image_memory_requirements2_(device, &info, &result);
      requirements_available = true;
    } else if (buffer_handle && buffer_memory_requirements2_) {
      VkBufferMemoryRequirementsInfo2 info{};
      info.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
      info.buffer = buffer_handle;
      VkMemoryRequirements2 result{};
      result.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
      result.pNext = &dedicated;
      buffer_memory_requirements2_(device, &info, &result);
      requirements_available = true;
    }
    VkMemoryAllocateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.allocationSize = requirements.size;
    info.memoryTypeIndex = memory_type;
    const bool pool_allowed = preload_active_ && requirements_available &&
                              !dedicated.requiresDedicatedAllocation &&
                              !dedicated.prefersDedicatedAllocation &&
                              requirements.size <= preload_memory_block_cap_;
    if (!pool_allowed) {
      VkMemoryDedicatedAllocateInfo dedicated_info{};
      dedicated_info.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
      dedicated_info.image = image_handle;
      dedicated_info.buffer = buffer_handle;
      if (requirements_available && dedicated.requiresDedicatedAllocation)
        info.pNext = &dedicated_info;
      const bool play_model_buffer = !preload_active_ && buffer_handle != VK_NULL_HANDLE;
      if (play_model_buffer && take_play_fault(preload_fault_.fail_next_play_model_allocations))
        check_allocation(static_cast<VkResult>(preload_fault_.injected_result),
                         "immutable resource memory");
      check_allocation(allocate_memory(device, &info, nullptr, &allocation, nullptr, optional_upload),
                       preload_active_ ? "dedicated preload resource memory"
                                       : "immutable resource memory");
      offset = 0;
      return;
    }
    const bool optimal_image = image_handle != VK_NULL_HANDLE;
    for (auto &entry : preload_memory_blocks_) {
      auto &block = entry.second;
      if (block.memory_type != memory_type || block.optimal_image != optimal_image)
        continue;
      const auto remainder = block.next_offset % requirements.alignment;
      const auto padding = remainder ? requirements.alignment - remainder : 0;
      if (padding > block.capacity - block.next_offset)
        continue;
      const auto next_offset = block.next_offset + padding;
      if (requirements.size > block.capacity - next_offset)
        continue;
      offset = next_offset;
      block.next_offset = next_offset + requirements.size;
      ++block.references;
      allocation = entry.first;
      return;
    }
    // Admission accounts for the whole native block, including unused tail
    // space, before allocating it. Existing slices require no extra residency.
    info.allocationSize = preload_memory_block_cap_;
    VkDeviceMemory acquired{};
    check_allocation(allocate_memory(device, &info, nullptr, &acquired, nullptr, optional_upload),
                     "preload memory block");
    try {
      preload_memory_blocks_.emplace(
          acquired, PreloadMemoryBlock{memory_type, optimal_image,
                                       info.allocationSize, requirements.size, 1});
    } catch (...) {
      release_memory(device, acquired, nullptr);
      throw;
    }
    allocation = acquired;
    offset = 0;
  }
  // Test hook (#496): true while a play-time fault still has failures left.
  static bool take_play_fault(std::size_t &remaining) noexcept {
    if (!remaining)
      return false;
    --remaining;
    return true;
  }
  static void check_allocation(VkResult result, const char *what) {
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY ||
        result == VK_ERROR_MEMORY_MAP_FAILED || result == VK_ERROR_TOO_MANY_OBJECTS)
      throw PreloadAllocationFailure(result, what);
    check(result, what);
  }
  void destroy_buffer(Buffer &buffer) noexcept {
    if (buffer.buffer)
      wait_spare_slots_before_destroy();
    release_finished_buffer(buffer);
  }
  // For a buffer that no submitted scene uses any more.
  void release_finished_buffer(Buffer &buffer) noexcept {
    if (buffer.memory && buffer.mapped)
      f.vkUnmapMemory(device, buffer.memory);
    if (buffer.buffer)
      f.vkDestroyBuffer(device, buffer.buffer, nullptr);
    if (buffer.memory)
      release_memory(device, buffer.memory, nullptr);
    buffer = {};
  }
  void discard_model_buffer(std::uint64_t key) noexcept {
    const auto found = model_buffers.find(key);
    if (found == model_buffers.end())
      return;
    for (Buffer *buffer : {&found->second.local, &found->second.staging,
                           &found->second.indices, &found->second.index_staging})
      destroy_buffer(*buffer);
    model_buffers.erase(found);
  }
  void stop_preload_oversized(VkDeviceSize bytes) noexcept {
    preload_stopped_ = true;
    if (preload_stop_.reason == PreloadStopReason::none) {
      preload_stop_.reason = PreloadStopReason::oversized_upload;
      preload_stop_.requested_bytes = bytes;
    }
  }
  void stop_preload(VkResult result) noexcept {
    if (!preload_stopped_) ++memory_pressure.preload_stops;
    preload_stopped_ = true;
    if (preload_stop_.reason != PreloadStopReason::budget_denied) {
      preload_stop_.vk_result = result;
      if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        preload_stop_.reason = PreloadStopReason::out_of_device_memory;
      else if (result == VK_ERROR_OUT_OF_HOST_MEMORY)
        preload_stop_.reason = PreloadStopReason::out_of_host_memory;
      else
        preload_stop_.reason = PreloadStopReason::allocation_failed;
    }
  }

public:
#include "texture_memory.inc"
  void begin_preload() {
    settle();
    if (!device)
      init(); // Required initialization is not an optional allocation attempt.
    if (preload_active_)
      throw std::runtime_error("Vulkan scene renderer: nested preload phase");
    preload_geometry_nanoseconds_ = preload_hash_nanoseconds_ = 0;
    preload_image_nanoseconds_ = preload_staging_nanoseconds_ = 0;
    preload_record_nanoseconds_ = preload_flush_nanoseconds_ = 0;
    preload_wait_nanoseconds_ = preload_submit_nanoseconds_ = 0;
    preload_budget_nanoseconds_ = preload_allocate_nanoseconds_ = 0;
    // A previous lazy scene may have grown the shared buffer beyond this
    // phase's bound. Its fence is complete before releasing that allocation.
    if (texUpload.size > preload_batch_cap_)
      destroy_buffer(texUpload);
    trim_spare_uploads();
    preload_active_ = true;
  }
  // Builds the scene pipeline at `index` of kWarmScenePipelines, and returns false past
  // the end of the list. The first use of a pipeline makes the graphics driver compile
  // its shaders, which can take 100 ms; done here, that wait is part of mission loading
  // and not of the first shot fired. Call between begin_preload() and end_preload().
  bool warm_scene_pipeline(std::size_t index) {
    if (index >= kWarmScenePipelines.size())
      return false;
    if (!preload_active_)
      throw std::runtime_error("Vulkan scene renderer: pipelines warmed outside preload");
    const std::uint64_t key = kWarmScenePipelines[index];
    const auto flag = [key](unsigned bit) { return (key >> bit & 1) != 0; };
    const bool lit = flag(59);
    if (lit && !lighting_settings.enabled)
      return true;
    // Without the compute passes these models take the CPU route and its pipelines.
    const bool native_transparent = flag(63);
    if (native_transparent && !native_alpha_ready())
      return true;
    warming_scene_pipelines_ = true;
    struct Finished {
      bool &warming;
      ~Finished() { warming = false; }
    } finished{warming_scene_pipelines_};
    const auto build = [&] {
      pipeline(PipelineKey::unpacked(key), flag(57), flag(58), lit, flag(61), flag(62), flag(60),
               native_transparent);
    };
    if (!native_transparent) {
      build();
      return true;
    }
    try {
      check(native_alpha_scene_pipeline_failure_for_test.load(), "native alpha scene pipeline");
      build();
    } catch (const std::exception &error) {
      // No model is admitted yet, so all of them can still take the CPU route.
      native_alpha_ready_.store(false);
      MW3_LOG(W, "Native alpha unavailable: %s; retaining CPU model admission\n", error.what());
    }
    return true;
  }
  unsigned native_alpha_scene_pipelines_for_test() const {
    return unsigned(std::count_if(pipelines.begin(), pipelines.end(),
                                  [](const auto &entry) { return (entry.first >> 63) != 0; }));
  }
  void flush_preload() {
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxPreload, 0u);
    mw34::timing::ScopedDuration flush_timer(
        gpu_resource_timing_.enabled ? &preload_flush_nanoseconds_ : nullptr);
    if (!preload_batch_recording_) {
      settle();
      return;
    }
    vk_trace_.on_before_cmd_end(preload_trace_handle_, cmd);
    const VkResult preload_end_r = f.vkEndCommandBuffer(cmd);
    vk_trace_.on_cmd_ended(preload_trace_handle_, preload_end_r);
    if (preload_end_r != VK_SUCCESS) {
      vk_trace_.abandon_record(preload_trace_handle_);
      check(preload_end_r, "end preload batch");
    }
    preload_batch_recording_ = false;
    try {
      check(f.vkResetFences(device, 1, &fence), "reset preload batch fence");
    } catch (...) {
      vk_trace_.abandon_record(preload_trace_handle_);
      throw;
    }
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &cmd;
    {
      mw34::timing::ScopedDuration submit_timer(
          gpu_resource_timing_.enabled ? &preload_submit_nanoseconds_ : nullptr);
      check(vk_trace_.submit(preload_trace_handle_, [&] {
              return f.vkQueueSubmit(queue, 1, &submit_info, fence);
            }),
            "submit preload batch");
    }
    preload_trace_handle_ = {};
    ++preload_batch_submissions_;
    preload_batch_inflight_ = true;
    scene_pending = true;
    settle();
  }
  void finalize_preload() {
    require_preload();
    flush_preload();
    if (gpu_resource_timing_.enabled)
      MW3_LOG(I,
                   "[PRELOAD_PROFILE] geometry_us=%llu hash_us=%llu image_us=%llu "
                   "staging_us=%llu record_us=%llu flush_us=%llu budget_us=%llu allocate_us=%llu "
                   "wait_us=%llu submit_us=%llu\n",
                   (unsigned long long)(preload_geometry_nanoseconds_ / 1000),
                   (unsigned long long)(preload_hash_nanoseconds_ / 1000),
                   (unsigned long long)(preload_image_nanoseconds_ / 1000),
                   (unsigned long long)(preload_staging_nanoseconds_ / 1000),
                   (unsigned long long)(preload_record_nanoseconds_ / 1000),
                   (unsigned long long)(preload_flush_nanoseconds_ / 1000),
                   (unsigned long long)(preload_budget_nanoseconds_ / 1000),
                   (unsigned long long)(preload_allocate_nanoseconds_ / 1000),
                   (unsigned long long)(preload_wait_nanoseconds_ / 1000),
                   (unsigned long long)(preload_submit_nanoseconds_ / 1000));
  }
  void end_preload() noexcept {
    preload_active_ = false;
    // Exception cleanup never submits or waits. Submitted resources stay alive
    // until settle() observes their fence; unsubmitted commands can be abandoned.
    if (preload_batch_inflight_)
      return;
    for (const auto &pending : pending_preload_textures_) {
      const auto found = textures.find(pending.key);
      if (found != textures.end()) {
        destroy(found->second);
        textures.erase(found);
      }
    }
    for (const auto key : pending_preload_models_)
      discard_model_buffer(key);
    pending_preload_textures_.clear();
    pending_preload_models_.clear();
    if (preload_trace_handle_.active && !preload_trace_handle_.submitted) {
      vk_trace_.abandon_record(preload_trace_handle_);
    }
    preload_trace_handle_ = {};
    preload_batch_recording_ = false;
    preload_batch_bytes_ = preload_texture_bytes_ = 0;
  }
  void reset_preload() noexcept {
    preload_stopped_ = false;
    preload_stop_ = {};
    preload_allocation_attempts_ = preload_allocation_successes_ = 0;
    preload_batch_submissions_ = preload_peak_pending_ = 0;
    preload_peak_bytes_ = 0;
  }
  void set_preload_batch_cap_for_test(VkDeviceSize bytes) {
    if (preload_active_ || preload_pending_count() || bytes < 4 || bytes > kPreloadBatchCap)
      throw std::runtime_error("Invalid test preload batch cap");
    settle();
    preload_batch_cap_ = bytes;
    if (texUpload.size > bytes)
      destroy_buffer(texUpload);
  }
  void set_preload_memory_block_cap_for_test(VkDeviceSize bytes) {
    if (preload_active_ || !preload_memory_blocks_.empty() || !bytes ||
        bytes > kPreloadMemoryBlockCap)
      throw std::runtime_error("Invalid test preload memory block cap");
    preload_memory_block_cap_ = bytes;
  }
  std::size_t preload_memory_block_count() const { return preload_memory_blocks_.size(); }
  bool texture_memory_shared_for_test(std::uint64_t first, std::uint64_t second) const {
    return textures.at(first).memory == textures.at(second).memory;
  }
  bool model_texture_memory_separate_for_test(std::uint64_t model_key,
                                             std::uint64_t texture_key) const {
    return model_buffers.at(model_key).local.memory != textures.at(texture_key).memory;
  }
  std::array<VkDeviceSize, 4> model_memory_for_test(std::uint64_t key) const {
    const auto &buffer = model_buffers.at(key).local;
    const auto block = preload_memory_blocks_.find(buffer.memory);
    return {buffer.memory_offset, buffer.memory_size, buffer.memory_alignment,
            block == preload_memory_blocks_.end() ? 0 : block->second.capacity};
  }
  std::size_t preload_memory_block_count_for_test() const {
    return preload_memory_blocks_.size();
  }
  std::array<VkDeviceSize, 4> texture_memory_for_test(std::uint64_t key) const {
    const auto &texture = textures.at(key);
    const auto block = preload_memory_blocks_.find(texture.memory);
    return {texture.memory_offset, texture.memory_size, texture.memory_alignment,
            block == preload_memory_blocks_.end() ? 0 : block->second.capacity};
  }
  TextureSource texture_source_for_test(std::uint64_t key) const {
    return textures.at(key).source;
  }
  mw34::texture_staging::Pack16 texture_format_for_test(std::uint64_t key) const {
    return textures.at(key).pack;
  }
  unsigned texture_levels_for_test(std::uint64_t key) const { return textures.at(key).levels; }
  // Checks only: switch 16-bit formats off (a mask of pack16_bit values), on
  // top of what the device supports.
  void set_pack16_disabled_for_test(unsigned mask) { pack16_disabled_for_test_ = mask; }
  // The 16-bit formats textures may use now (the device's, less the checks' mask).
  unsigned pack16_allowed_for_test() const { return pack16_allowed(); }
  // Copies a resident texture's base level back to the CPU, so checks can
  // compare what reached the card with what staging should have written: RGBA8
  // texels as they are, and a 16-bit image's texels each as its 16-bit value.
  std::vector<std::uint32_t> texture_pixels_for_test(std::uint64_t key) {
    settle();
    const auto &texture = textures.at(key);
    if (!texture.valid)
      throw std::runtime_error("Reading back a texture that holds no pixels");
    const bool sixteen_bit = texture.pack != mw34::texture_staging::Pack16::none;
    const std::size_t texel_count = std::size_t(texture.width) * texture.height;
    const VkDeviceSize bytes = VkDeviceSize(texel_count) * (sixteen_bit ? 2 : 4);
    ensure(readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    cc_mw3_re::frame_trace::ScopedEvent aux_scope(
        cc_mw3_re::frame_trace::EventKind::Scope, false,
        cc_mw3_re::frame_trace::active_recorder(),
        trace::kVkScopeAuxTextureReadback, 0u);
    trace::VkFrameTrace::ScopedRecord aux_trace(
        vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxTextureReadback);
    check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(f.vkBeginCommandBuffer(cmd, &begin_info), "begin texture readback");
    aux_trace.on_cmd_began(cmd);
    barrier(texture.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    copyOut(texture.image, readback.buffer, 0, VK_IMAGE_ASPECT_COLOR_BIT, texture.width,
            texture.height);
    VkMemoryBarrier host_read{};
    host_read.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_read.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    f.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                           &host_read, 0, nullptr, 0, nullptr);
    barrier(texture.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    aux_trace.on_before_cmd_end(cmd);
    const VkResult tex_rb_end_r = f.vkEndCommandBuffer(cmd);
    aux_trace.on_cmd_ended(tex_rb_end_r);
    check(tex_rb_end_r, "end texture readback");
    check(f.vkResetFences(device, 1, &fence), "reset fence");
    VkSubmitInfo submit_info{};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &cmd;
    check(aux_trace.submit([&] {
            return f.vkQueueSubmit(queue, 1, &submit_info, fence);
          }),
          "submit texture readback");
    check(vk_trace_.wait_fence(
              trace::Stream::Scene, trace::WaitKind::AuxFenceWait, [&] {
                return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                         10000000000ULL);
              }),
          "wait texture readback");
    vk_trace_.collect_completed(trace::Stream::Scene);
    std::vector<std::uint32_t> pixels(texel_count);
    if (!sixteen_bit) {
      std::memcpy(pixels.data(), readback.mapped, bytes);
      return pixels;
    }
    std::vector<std::uint16_t> packed(texel_count);
    std::memcpy(packed.data(), readback.mapped, bytes);
    std::copy(packed.begin(), packed.end(), pixels.begin());
    return pixels;
  }
  void discard_texture_for_test(std::uint64_t key) {
    if (preload_active_ || preload_pending_count())
      throw std::runtime_error("Discarding a texture during preload");
    settle();
    const auto found = textures.find(key);
    if (found != textures.end()) {
      destroy(found->second);
      textures.erase(found);
    }
  }
  std::size_t preload_batch_submissions() const { return preload_batch_submissions_; }
  std::size_t preload_pending_count() const {
    return pending_preload_textures_.size() + pending_preload_models_.size();
  }
  std::size_t preload_peak_pending() const { return preload_peak_pending_; }
  VkDeviceSize preload_peak_bytes() const { return preload_peak_bytes_; }
  bool texture_completed(std::uint64_t key, std::uint64_t hash,
                         unsigned width, unsigned height) const {
    const auto found = textures.find(key);
    return found != textures.end() && found->second.valid && found->second.hash == hash &&
           found->second.width == width && found->second.height == height;
  }
  bool preload_stopped() const noexcept { return preload_stopped_; }
  const PreloadStopInfo &preload_stop_info() const noexcept { return preload_stop_; }
  void stop_preload_host_allocation() noexcept { stop_preload(VK_ERROR_OUT_OF_HOST_MEMORY); }
  struct ZoomVramStats {
    std::uint64_t cap_bytes{};
    std::uint64_t target_allocations{};
    std::size_t live_allocations{};
    std::uint64_t zoom_open_transitions{};
    std::uint64_t zoom_close_transitions{};
    std::uint64_t zoom_target_alloc_growth{};
    bool zoom_allocs_unchanged{true};
    bool both_depth_snapshots_valid{};
    std::uint64_t tracked_device_local_bytes{};
    std::uint64_t peak_tracked_device_local_bytes{};
    std::uint64_t denied_optional_uploads{};
    std::uint64_t target_failures{};
  };
  void set_optional_upload_cap_bytes(std::uint64_t bytes) noexcept {
    optional_upload_cap_bytes_ = bytes;
  }
  std::uint64_t optional_upload_cap_bytes() const noexcept {
    return optional_upload_cap_bytes_;
  }
  void set_zoom_stats_enabled(bool enabled) noexcept { zoom_stats_enabled_ = enabled; }
  ZoomVramStats zoom_vram_stats() const noexcept {
    return {optional_upload_cap_bytes_,
            target_allocation_count_,
            memory_allocations_.size(),
            zoom_open_transitions_,
            zoom_close_transitions_,
            zoom_target_alloc_growth_,
            zoom_target_alloc_growth_ == 0ULL,
            zoom_depth_snapshots_valid(),
            current_tracked_device_local_bytes_,
            peak_tracked_device_local_bytes_,
            denied_optional_uploads_,
            target_failure_count_};
  }
  bool first_target_failure_recorded_for_test() const noexcept {
    return first_target_failure_.valid;
  }
  TargetFaultKind first_target_failure_kind_for_test() const noexcept {
    return first_target_failure_.kind;
  }
  const char *last_target_transaction_outcome_for_test() const noexcept {
    return target_transaction_outcome_name(last_target_transaction_outcome_);
  }
  unsigned last_target_transaction_attempts_for_test() const noexcept {
    return last_target_transaction_attempts_;
  }
  std::size_t target_transaction_log_count_for_test() const noexcept {
    return target_failure_log_count_;
  }
  std::size_t target_alloc_log_count_for_test() const noexcept {
    return target_alloc_log_count_;
  }
  bool last_target_failure_size_known_for_test() const noexcept {
    return last_target_transaction_record_.size_known;
  }
  bool last_target_failure_heap_known_for_test() const noexcept {
    return last_target_transaction_record_.heap_known;
  }
  TargetFaultKind last_target_failure_kind_for_test() const noexcept {
    return last_target_transaction_record_.kind;
  }
  void set_preload_fault(const PreloadFaultInjection &fault) {
    preload_fault_ = fault;
    reserved_target_faults_ = 0;
  }
  unsigned reserved_target_faults_for_test() const noexcept { return reserved_target_faults_; }
  unsigned zoom_main_depth_target_for_test() const noexcept { return zoom_main_depth_target_; }
  unsigned zoom_pass_depth_target_for_test() const noexcept { return zoom_pass_depth_target_; }
  bool zoom_flare_ready_for_test() const noexcept { return flare_zoom_ready_; }
  std::size_t preload_allocation_attempts() const { return preload_allocation_attempts_; }
  std::size_t preload_allocation_successes() const { return preload_allocation_successes_; }
  std::size_t live_allocation_count() const { return memory_allocations_.size(); }
  std::uint64_t tracked_device_local_bytes() const {
    std::uint64_t total = 0;
    for (unsigned heap = 0; heap < memory.memoryHeapCount; ++heap)
      if (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        total += tracked_heap_bytes(heap);
    return total;
  }
  bool texture_resident(std::uint64_t key) const {
    const auto found = textures.find(key);
    return found != textures.end() && found->second.valid;
  }
  bool partial_texture(std::uint64_t key) const {
    const auto found = textures.find(key);
    return found != textures.end() && !found->second.valid;
  }
  std::size_t video_memory_full_log_count() const { return video_memory_full_log_count_; }
  std::size_t frame_skin_bones() const { return frame_skin_bones_; }
  // #521: the session this Renderer reports into; set before init().
  void set_health_session(sdlfe::HealthSession &session) { health_session_ = &session; }
  // For checks: the device fault report's registration.
  static Renderer *device_fault_owner_for_test() { return fault_owner().load(); }
  // For the FSR probe in the adapter checks. Handles are borrowed; the renderer still owns them.
  struct VulkanDeviceForTest {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    VkQueue queue;
    unsigned queue_family_index;
    PFN_vkGetDeviceProcAddr get_device_proc_addr;
    VkPhysicalDeviceFeatures enabled_features;
    std::uint32_t instance_api_version;
    std::vector<std::string> enabled_extensions;
  };
  VulkanDeviceForTest vulkan_device_for_test() const {
    return {instance, gpu, device, queue, family, f.vkGetDeviceProcAddr,
            enabled_device_features_, instance_api_version_, enabled_device_extensions_};
  }
  bool device_fault_enabled_for_test() const { return device_fault_info_ != DeviceFaultInfoFn{}; }
  // #521 test switch MW3_TEST_DEVICE_LOST: from this long after the call, the
  // next present first submits a compute dispatch that never ends, so the GPU
  // timeout resets the driver and the game takes its real lost-device path.
  void hang_gpu_after(std::chrono::steady_clock::duration delay) {
    hang_gpu_at_ = std::chrono::steady_clock::now() + delay;
  }
  sdlfe::HealthSession &health_session() const { return *health_session_; }
  // Each heap's size and use: the driver's figures where VK_EXT_memory_budget
  // gives them, the game's tracked allocations otherwise. The one budget read.
  std::vector<sdlfe::HeapFigures> memory_report() const {
    std::vector<sdlfe::HeapFigures> heaps;
    for (unsigned heap = 0; heap < memory.memoryHeapCount; ++heap) {
      sdlfe::HeapFigures report;
      report.index = heap;
      report.size_bytes = memory.memoryHeaps[heap].size;
      report.device_local = memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
      VkDeviceSize used = 0, budget = 0;
      report.driver_figures = heap_budget(heap, used, budget);
      report.used_bytes = report.driver_figures ? used : tracked_heap_bytes(heap);
      report.budget_bytes = report.driver_figures ? budget : 0;
      heaps.push_back(report);
    }
    return heaps;
  }
  // The render thread's latest health figures (refresh_health_snapshot).
  sdlfe::HealthSnapshot health_snapshot() const {
    std::lock_guard lock(health_mutex_);
    return health_snapshot_;
  }
  std::uint64_t render_frame() const { return render_frame_; }
  void free_unused_model_buffers_for_test(std::uint64_t min_age_frames) {
    free_unused_model_buffers(min_age_frames);
  }
  void free_unused_textures_for_test(std::uint64_t min_age_frames) {
    free_unused_textures(min_age_frames);
  }
  // Ages resources without rendering, and marks one texture as just used.
  void advance_render_frames_for_test(std::uint64_t frames) { render_frame_ += frames; }
  void mark_texture_used_for_test(std::uint64_t key) {
    textures.at(key).last_used_frame = render_frame_;
  }
  void mark_model_used_for_test(std::uint64_t key) {
    model_buffers.at(key).last_used_frame = render_frame_;
  }
  // A retained shadow caster drawn with this texture, also in this frame's list.
  void plant_fixture_caster_for_test(std::uint64_t texture_key) {
    FixtureCaster caster;
    caster.texture = &textures.at(texture_key);
    auto &planted = fixtureCasters[{texture_key, 0}] = caster;
    fixtureFrameCasters.push_back(&planted);
  }
  // Retained and this-frame casters still pointing at the texture.
  std::size_t fixture_casters_using_texture_for_test(std::uint64_t texture_key) const {
    const auto found = textures.find(texture_key);
    const Tex *texture = found == textures.end() ? nullptr : &found->second;
    std::size_t count = fixtureFrameCasters.size();
    for (const auto &[key, caster] : fixtureCasters)
      if (key.first == texture_key || (texture && caster.texture == texture))
        ++count;
    return count;
  }
  bool texture_awaiting_pixels(std::uint64_t key) const {
    return textures_awaiting_pixels_.count(key) != 0;
  }
  // Keys of textures freed since the last call, for the frontend to drop their
  // upload receipts (#496). Safe to call from the game thread while render()
  // runs on the render worker.
  bool freed_textures_waiting() const {
    return freed_textures_waiting_.load(std::memory_order_acquire);
  }
  std::vector<std::uint64_t> take_freed_texture_keys() {
    if (!freed_textures_waiting_.load(std::memory_order_acquire))
      return {};
    std::lock_guard lock(freed_texture_mutex_);
    freed_textures_waiting_.store(false, std::memory_order_relaxed);
    return std::exchange(freed_texture_keys_, {});
  }
  bool model_uploaded(std::uint64_t key) const {
    const auto found = model_buffers.find(key);
    return found != model_buffers.end() && found->second.uploaded;
  }
  bool partial_model(std::uint64_t key) const {
    const auto found = model_buffers.find(key);
    return found != model_buffers.end() && !found->second.uploaded;
  }
  VkDeviceSize texture_staging_size() const { return texUpload.size; }
  bool texture_staging_mapped() const { return texUpload.mapped != nullptr; }

private:
  static void check(VkResult r, const char *what) {
    if (r == VK_SUCCESS)
      return;
    const std::string message = std::string("Vulkan scene renderer: ") + what + " failed (" +
                                std::to_string(int(r)) + ")";
    if (r == VK_ERROR_DEVICE_LOST) {
      report_device_fault_once();
      throw DeviceLost(message);
    }
    throw std::runtime_error(message);
  }
  // Load required entry points explicitly. A presentation request probes the
  // actual window surface before selecting a graphics queue; a headless render
  // does not. Requested quality features fail visibly if the device lacks their
  // contracts.
  void init(cc_mw3_re::platform::NativeWindowHandle forPresent = nullptr) {
    const bool bridge_requested = bridge_config.dxgi_present;
    if (surface_source.create && bridge_requested)
      throw std::runtime_error(
          "Native Vulkan WSI cannot use a DXGI presentation device");
    if (bridge_requested && exclusiveRequested())
      throw std::runtime_error(
          "DXGI presentation bridge requires windowed or borderless mode");
    if (!loader.load())
      throw std::runtime_error(
          "Vulkan scene renderer: system Vulkan loader unavailable");
    auto get = loader.get_instance_proc_addr();
    if (!get)
      throw std::runtime_error(
          "Vulkan scene renderer: vkGetInstanceProcAddr unavailable");
    auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(
        get(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "MW34 Direct3D scene renderer";
    instance_api_version_ = VK_API_VERSION_1_1;
    if (bridge_config.fsr && bridge_config.fsr_generation != 3) {
      // FSR 4 needs a newer Vulkan than the rest of the renderer.
      const auto get_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
          get(nullptr, "vkEnumerateInstanceVersion"));
      std::uint32_t newest = 0;
      if (get_version && get_version(&newest) == VK_SUCCESS &&
          newest >= mw34::fsr::Fsr4DeviceFeatures::kVulkanVersion)
        instance_api_version_ = mw34::fsr::Fsr4DeviceFeatures::kVulkanVersion;
    }
    app.apiVersion = instance_api_version_;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    const char *layer = "VK_LAYER_KHRONOS_validation";
    if (bridge_config.vk_validation) {
      ici.enabledLayerCount = 1;
      ici.ppEnabledLayerNames = &layer;
    }
    std::vector<const char *> instanceExtensions;
    auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        get(nullptr, "vkEnumerateInstanceExtensionProperties"));
    unsigned available_count = 0;
    std::vector<VkExtensionProperties> available;
    if (enumerate && enumerate(nullptr, &available_count, nullptr) == VK_SUCCESS) {
      available.resize(available_count);
      enumerate(nullptr, &available_count, available.data());
    }
    auto has = [&](const char *e) {
      for (const auto &p : available)
        if (!std::strcmp(p.extensionName, e))
          return true;
      return false;
    };
    // VK_EXT_full_screen_exclusive may only be enabled on a device whose instance has this one.
    bool surface_capabilities2_enabled = false;
    if (surface_source.create) {
      instanceExtensions = surface_source.extensions;
      const char *capabilities2 = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
      const bool already_listed =
          std::any_of(instanceExtensions.begin(), instanceExtensions.end(),
                      [&](const char *name) { return !std::strcmp(name, capabilities2); });
      if (!already_listed && has(capabilities2))
        instanceExtensions.push_back(capabilities2);
      surface_capabilities2_enabled = already_listed || has(capabilities2);
    } else {
      const char *plat_surface_ext =
          cc_mw3_re::platform::get_platform_surface_extension_name();
      if (plat_surface_ext && has(VK_KHR_SURFACE_EXTENSION_NAME) &&
          has(plat_surface_ext))
        instanceExtensions = {VK_KHR_SURFACE_EXTENSION_NAME, plat_surface_ext};
      if (exclusiveRequested()) {
        if (!has(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME) ||
            !has(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
          throw std::runtime_error("Vulkan exclusive fullscreen instance "
                                   "extensions are unavailable");
        instanceExtensions.push_back(
            VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        instanceExtensions.push_back(
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
      }
    }
    ici.enabledExtensionCount = unsigned(instanceExtensions.size());
    ici.ppEnabledExtensionNames = instanceExtensions.data();
    check(createInstance(&ici, nullptr, &instance), "create instance");
#define MW34_VK_LOAD(n)                                                        \
  f.n = reinterpret_cast<PFN_##n>(get(instance, #n));                          \
  if (!f.n)                                                                    \
    throw std::runtime_error("Vulkan scene renderer: " #n " missing");
    MW34_VK_FNS(MW34_VK_LOAD)
#define MW34_VK_OPT(n) f.n = reinterpret_cast<PFN_##n>(get(instance, #n));
    if (!instanceExtensions.empty()) {
      MW34_VK_WSI_FNS(MW34_VK_OPT)
    }
    memory_properties2_ = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(
        get(instance, "vkGetPhysicalDeviceMemoryProperties2"));
    if (!memory_properties2_)
      memory_properties2_ = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(
          get(instance, "vkGetPhysicalDeviceMemoryProperties2KHR"));
    VkSurfaceKHR probe{};
    if (surface_source.create && forPresent) {
      windowSurface = surface_source.create(instance);
      if (!windowSurface)
        throw std::runtime_error("SDL did not create a Vulkan window surface");
      probe = windowSurface;
      presentWindow = forPresent;
    } else if (!bridge_requested && forPresent && !instanceExtensions.empty()) {
#if defined(_WIN32)
      if (f.vkCreateWin32SurfaceKHR) {
        probe = cc_mw3_re::platform::create_win32_surface(
            instance, forPresent, f.vkCreateWin32SurfaceKHR);
      }
#endif
    }
    unsigned count = 0;
    check(f.vkEnumeratePhysicalDevices(instance, &count, nullptr),
          "enumerate devices");
    std::vector<VkPhysicalDevice> gpus(count);
    check(f.vkEnumeratePhysicalDevices(instance, &count, gpus.data()),
          "enumerate devices");
    // Prefer a discrete GPU with a graphics queue, then any device with one.
    int best = -1;
    std::uint32_t selected_timestamp_valid_bits = 0u;
    float selected_timestamp_period = 0.0f;
    std::string surface_failure;
    for (auto g : gpus) {
      unsigned n = 0;
      f.vkGetPhysicalDeviceQueueFamilyProperties(g, &n, nullptr);
      std::vector<VkQueueFamilyProperties> q(n);
      f.vkGetPhysicalDeviceQueueFamilyProperties(g, &n, q.data());
      VkPhysicalDeviceProperties p{};
      f.vkGetPhysicalDeviceProperties(g, &p);
      for (unsigned i = 0; i < n; ++i)
        if (q[i].queueCount && (q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            (!(effects_settings.enabled || bridge_config.lens_flare ||
               bridge_config.canopy_drops || bridge_config.temporal_inputs ||
               bridge_config.world_rain) ||
             (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT))) {
          if (forPresent && !bridge_requested) {
            VkBool32 ok = VK_FALSE;
            VkSurfaceCapabilitiesKHR c{};
            if (!probe)
              continue;
            const auto support =
                f.vkGetPhysicalDeviceSurfaceSupportKHR(g, i, probe, &ok);
            if (support != VK_SUCCESS || !ok) {
              surface_failure = std::string(p.deviceName) +
                                " surface support " +
                                std::to_string(int(support)) +
                                " (supported=" + std::to_string(ok) + ")";
              continue;
            }
            const auto capabilities =
                f.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g, probe, &c);
            if (capabilities != VK_SUCCESS) {
              surface_failure = std::string(p.deviceName) +
                                " surface capabilities " +
                                std::to_string(int(capabilities));
              continue;
            }
          }
          const int score =
              p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
          if (score > best) {
            best = score;
            gpu = g;
            family = i;
            device_name = p.deviceName;
            driver_version = p.driverVersion;
            queue_supports_compute_ = (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 &&
                                      !graphics_queue_without_compute_for_test.load();
            selected_timestamp_valid_bits = q[i].timestampValidBits;
            selected_timestamp_period = p.limits.timestampPeriod;
          }
          break;
        }
    }
    if (!gpu && forPresent && !bridge_requested) {
      if (surface_source.create)
        throw std::runtime_error(
            "No Vulkan adapter can present to the SDL surface: " +
            surface_failure);
      if (probe)
        f.vkDestroySurfaceKHR(instance, probe, nullptr);
      presentable = false;
      return;
    }
    if (!gpu)
      throw std::runtime_error("Vulkan scene renderer: no graphics device");
    f.vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
    VkFormatProperties depthProperties{};
    f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_D32_SFLOAT,
                                          &depthProperties);
    const VkFormatFeatureFlags depthNeed =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if ((depthProperties.optimalTilingFeatures & depthNeed) != depthNeed)
      throw std::runtime_error("GPU does not support required 32-bit "
                               "floating-point depth attachments and blits");
    if (bridge_config.lens_flare &&
        !(depthProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
      throw std::runtime_error("GPU cannot sample the depth attachment for lens flares");
    VkFormatProperties cp{};
    f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R5G6B5_UNORM_PACK16,
                                          &cp);
    const VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
    rgba = require_rgba8 || (cp.optimalTilingFeatures & need) != need;
    float priority = 1;
    VkDeviceQueueCreateInfo q{};
    q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &q;
    VkPhysicalDeviceFeatures enabled{};
    if (use_native_geometry) {
      VkPhysicalDeviceFeatures supported{};
      f.vkGetPhysicalDeviceFeatures(gpu, &supported);
      if (!supported.shaderClipDistance)
        throw std::runtime_error("GPU geometry requires shaderClipDistance");
      enabled.shaderClipDistance = VK_TRUE;
      enabled.shaderInt64 = supported.shaderInt64;
      enabled.shaderFloat64 = supported.shaderFloat64;
    }
    if (bridge_config.temporal_inputs) {
      // The temporal compute shader declares StorageImageExtendedFormats for
      // its rg32f motion and r8 validity writes. Format support alone does not
      // enable this shader capability on the logical device.
      VkPhysicalDeviceFeatures supported{};
      f.vkGetPhysicalDeviceFeatures(gpu, &supported);
      if (!supported.shaderStorageImageExtendedFormats) {
        const char *reason = "Temporal inputs require extended storage image formats";
        if (bridge_config.fsr)
          throw mw34::fsr::Unavailable(reason);
        throw std::runtime_error(reason);
      }
      enabled.shaderStorageImageExtendedFormats = VK_TRUE;
    }
    if (bridge_config.fsr) {
      // What the FSR 3.1.6 shaders declare, as reported by the validation layer. The SDK does
      // not check these itself. The matching extension is enabled further down.
      VkPhysicalDeviceFeatures supported{};
      f.vkGetPhysicalDeviceFeatures(gpu, &supported);
      if (!supported.shaderStorageImageReadWithoutFormat ||
          !supported.shaderStorageImageWriteWithoutFormat || !supported.shaderInt16)
        throw mw34::fsr::Unavailable(
            "FSR requires 16-bit shader integers and storage images without declared formats");
      enabled.shaderInt16 = VK_TRUE;
      enabled.shaderStorageImageReadWithoutFormat = VK_TRUE;
      enabled.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    }
    dci.pEnabledFeatures = &enabled;
    if (anisotropy() > 1) {
      VkPhysicalDeviceFeatures supported{};
      f.vkGetPhysicalDeviceFeatures(gpu, &supported);
      VkPhysicalDeviceProperties props{};
      f.vkGetPhysicalDeviceProperties(gpu, &props);
      if (!supported.samplerAnisotropy ||
          props.limits.maxSamplerAnisotropy < float(anisotropy()))
        throw std::runtime_error(
            "GPU does not support the requested anisotropic filtering level");
      VkFormatProperties tex{};
      f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R8G8B8A8_UNORM,
                                            &tex);
      const auto bits = VK_FORMAT_FEATURE_BLIT_SRC_BIT |
                        VK_FORMAT_FEATURE_BLIT_DST_BIT |
                        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
      if ((tex.optimalTilingFeatures & bits) != bits)
        throw std::runtime_error(
            "GPU cannot generate the RGBA8 mip chain required for AF");
      enabled.samplerAnisotropy = VK_TRUE;
      dci.pEnabledFeatures = &enabled;
    }
    probe_pack16_formats();
    if (world_filter_enabled()) {
      VkFormatProperties src{}, dst{};
      f.vkGetPhysicalDeviceFormatProperties(
          gpu, rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16,
          &src);
      f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R8G8B8A8_UNORM,
                                            &dst);
      if (!(src.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
          (dst.optimalTilingFeatures &
           (VK_FORMAT_FEATURE_BLIT_DST_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) !=
              (VK_FORMAT_FEATURE_BLIT_DST_BIT |
               VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        throw std::runtime_error(
            "GPU cannot provide the world filter color-copy/sampling contract");
    }
    const char *swapExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    const char *trace_calibrated_ext = nullptr;
    std::vector<const char *> deviceExtensions;
    {
      unsigned n = 0;
      std::vector<VkExtensionProperties> props;
      if (f.vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, nullptr) ==
          VK_SUCCESS) {
        props.resize(n);
        f.vkEnumerateDeviceExtensionProperties(gpu, nullptr, &n, props.data());
      }
      if (cc_mw3_re::frame_trace::is_enabled()) {
        trace_calibrated_ext = vk_trace_.probe_calibrated_extension(
            instance, gpu, get, props.data(), props.size());
        if (trace_calibrated_ext)
          deviceExtensions.push_back(trace_calibrated_ext);
      }
      for (const auto &p : props) {
        // The instance is Vulkan 1.1: enable the extension explicitly even on
        // devices exposing its promoted Vulkan 1.2 properties. No feature bit
        // exists to enable: the property gates module creation and admission.
        if (!std::strcmp(p.extensionName, VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME)) {
          const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
              get(instance, "vkGetPhysicalDeviceProperties2"));
          if (properties2) {
            screen_2d_float_controls_.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT_CONTROLS_PROPERTIES;
            VkPhysicalDeviceProperties2 properties{};
            properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            properties.pNext = &screen_2d_float_controls_;
            properties2(gpu, &properties);
            if (screen_2d_rounding_supported(screen_2d_float_controls_))
              deviceExtensions.push_back(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME);
          }
        }
        if (memory_properties2_ && !std::strcmp(p.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
          memory_budget_supported_ = true;
          deviceExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        }
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
        // #521: the driver's own account of a lost device, where it has one.
        if (!std::strcmp(p.extensionName, VK_EXT_DEVICE_FAULT_EXTENSION_NAME) &&
            device_fault_supported(get)) {
          deviceExtensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
          device_fault_features_.pNext = const_cast<void *>(dci.pNext);
          dci.pNext = &device_fault_features_;
        }
#endif
        if (!std::strcmp(p.extensionName, swapExt)) {
          bool native_surface_supported = false;
#if defined(_WIN32)
          native_surface_supported = (f.vkCreateWin32SurfaceKHR != nullptr);
#endif
          presentable = !instanceExtensions.empty() &&
                        (surface_source.create || native_surface_supported);
        }
        if (exclusiveRequested() &&
            exclusive_fullscreen_.is_extension(p.extensionName))
          exclusive_fullscreen_.set_device_exclusive(true);
        if (!exclusiveRequested() && surface_capabilities2_enabled &&
            exclusive_fullscreen_.is_extension(p.extensionName))
          exclusive_fullscreen_.allow_driver_opt_out();
      }
      if (bridge_config.fsr) {
        const char *derivatives = VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
        if (std::none_of(props.begin(), props.end(), [&](const auto &entry) {
              return !std::strcmp(entry.extensionName, derivatives);
            }))
          throw mw34::fsr::Unavailable(std::string("FSR requires ") + derivatives);
        // A driver can list the extension with only the other, quad mode.
        const auto get_features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
            get(instance, "vkGetPhysicalDeviceFeatures2"));
        VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR offered{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = &offered;
        if (get_features)
          get_features(gpu, &query);
        if (!offered.computeDerivativeGroupLinear)
          throw mw34::fsr::Unavailable("FSR requires linear compute shader derivatives");
        deviceExtensions.push_back(derivatives);
        fsr_derivative_features_.computeDerivativeGroupLinear = VK_TRUE;
        fsr_derivative_features_.pNext = const_cast<void *>(dci.pNext);
        dci.pNext = &fsr_derivative_features_;

        VkPhysicalDeviceProperties gpu_properties{};
        f.vkGetPhysicalDeviceProperties(gpu, &gpu_properties);
        constexpr auto fsr4_version = mw34::fsr::Fsr4DeviceFeatures::kVulkanVersion;
        fsr4_enabled_ =
            instance_api_version_ >= fsr4_version && gpu_properties.apiVersion >= fsr4_version &&
            mw34::fsr::Fsr4DeviceFeatures::supported(gpu, get_features, props);
        if (fsr4_enabled_) {
          const auto &names = mw34::fsr::Fsr4DeviceFeatures::kExtensions;
          deviceExtensions.insert(deviceExtensions.end(), names.begin(), names.end());
          dci.pNext = fsr4_features_.enable(dci.pNext);
        }
      }
      if (bridge_requested) {
        for (const auto *required :
             {"VK_KHR_external_memory_win32", "VK_KHR_win32_keyed_mutex"}) {
          const bool supported =
              std::any_of(props.begin(), props.end(), [&](const auto &entry) {
                return !std::strcmp(entry.extensionName, required);
              });
          if (!supported)
            throw std::runtime_error(std::string("DXGI sharing requires ") +
                                     required);
          deviceExtensions.push_back(required);
        }
      }
      if (exclusiveRequested() && !exclusive_fullscreen_.is_device_exclusive())
        throw std::runtime_error(
            "GPU does not support Vulkan exclusive fullscreen");
    }
    if (presentable) {
      deviceExtensions.push_back(swapExt);
      if (exclusive_fullscreen_.is_device_exclusive() ||
          exclusive_fullscreen_.can_opt_out_of_driver_exclusive())
        deviceExtensions.push_back(exclusive_fullscreen_.extension_name());
    }
    dci.enabledExtensionCount = unsigned(deviceExtensions.size());
    dci.ppEnabledExtensionNames = deviceExtensions.data();
    enabled_device_features_ = *dci.pEnabledFeatures;
    enabled_device_extensions_.clear();
    for (const auto *extension : deviceExtensions)
      enabled_device_extensions_.emplace_back(extension);
    VkResult create_device_result = f.vkCreateDevice(gpu, &dci, nullptr, &device);
    if (create_device_result == VK_ERROR_EXTENSION_NOT_PRESENT &&
        trace_calibrated_ext) {
      deviceExtensions.erase(
          std::remove(deviceExtensions.begin(), deviceExtensions.end(),
                      trace_calibrated_ext),
          deviceExtensions.end());
      dci.enabledExtensionCount = unsigned(deviceExtensions.size());
      dci.ppEnabledExtensionNames = deviceExtensions.data();
      enabled_device_extensions_.clear();
      for (const auto *extension : deviceExtensions)
        enabled_device_extensions_.emplace_back(extension);
      vk_trace_.on_calibrated_extension_rejected();
      create_device_result = f.vkCreateDevice(gpu, &dci, nullptr, &device);
    }
    // Without FSR the device is asked for less, so it is worth another try.
    const bool refused =
        create_device_result != VK_SUCCESS && create_device_result != VK_ERROR_DEVICE_LOST;
    if (refused && bridge_config.fsr)
      throw mw34::fsr::Unavailable("the graphics driver refused the features FSR needs (" +
                                   std::to_string(int(create_device_result)) + ")");
    check(create_device_result, "create device");
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
    if (device_fault_features_.deviceFault)
      device_fault_info_ = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(
          f.vkGetDeviceProcAddr(device, "vkGetDeviceFaultInfoEXT"));
#endif
    fault_owner().store(this);
#define MW34_VK_DLOAD(n)                                                       \
  f.n = reinterpret_cast<PFN_##n>(f.vkGetDeviceProcAddr(device, #n));          \
  if (!f.n)                                                                    \
    throw std::runtime_error("Vulkan scene renderer: " #n " missing");
    MW34_VK_DEV_FNS(MW34_VK_DLOAD)
    if (exclusive_fullscreen_.is_device_exclusive()) {
      exclusive_fullscreen_.init_device(instance, device, get,
                                        f.vkGetDeviceProcAddr);
    }
    // Blits are core rendering commands too (mips, FXAA and scaled targets),
    // even when this device does not have a window surface.
    f.vkCmdBlitImage = reinterpret_cast<PFN_vkCmdBlitImage>(
        f.vkGetDeviceProcAddr(device, "vkCmdBlitImage"));
    if (!f.vkCmdBlitImage)
      throw std::runtime_error("Vulkan image blits unavailable");
    if (presentable || bridge_requested) {
      if (!bridge_requested) {
        MW34_VK_SWAP_FNS(MW34_VK_DLOAD)
      } else {
        f.vkCmdClearColorImage = reinterpret_cast<PFN_vkCmdClearColorImage>(
            f.vkGetDeviceProcAddr(device, "vkCmdClearColorImage"));
        if (!f.vkCmdClearColorImage)
          throw std::runtime_error("DXGI color clear unavailable");
      }
      VkSemaphoreCreateInfo sci{};
      sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
      if (!bridge_requested)
        check(f.vkCreateSemaphore(device, &sci, nullptr, &acquired),
              "semaphore");
      VkCommandPoolCreateInfo ppi{};
      ppi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      ppi.queueFamilyIndex = family;
      check(f.vkCreateCommandPool(device, &ppi, nullptr, &presentPool),
            "present command pool");
      VkCommandBufferAllocateInfo pai{};
      pai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      pai.commandPool = presentPool;
      pai.commandBufferCount = 1;
      check(f.vkAllocateCommandBuffers(device, &pai, &presentCmd),
            "present command buffer");
      VkFenceCreateInfo pfi{};
      pfi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      check(f.vkCreateFence(device, &pfi, nullptr, &presentFence),
            "present fence");
    }
    f.vkGetDeviceQueue(device, family, 0, &queue);
    VkPhysicalDeviceProperties allocation_properties{};
    f.vkGetPhysicalDeviceProperties(gpu, &allocation_properties);
    if (allocation_properties.apiVersion >= VK_API_VERSION_1_1) {
      image_memory_requirements2_ = reinterpret_cast<PFN_vkGetImageMemoryRequirements2>(
          f.vkGetDeviceProcAddr(device, "vkGetImageMemoryRequirements2"));
      buffer_memory_requirements2_ = reinterpret_cast<PFN_vkGetBufferMemoryRequirements2>(
          f.vkGetDeviceProcAddr(device, "vkGetBufferMemoryRequirements2"));
    }
    // In-memory pipeline cache owned by this device so the Vulkan driver can
    // reuse compiled shader stages and state across lazy pipeline variants
    // without disk serialization or pretending cold variants were precreated.
    VkPipelineCacheCreateInfo pipeline_cache_info{};
    pipeline_cache_info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    check(f.vkCreatePipelineCache(device, &pipeline_cache_info, nullptr,
                                  &pipelineCache),
          "pipeline cache");
    if (bridge_requested) {
      const auto properties2 =
          reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
              get(instance, "vkGetPhysicalDeviceProperties2"));
      if (!properties2)
        throw std::runtime_error("DXGI sharing requires Vulkan 1.1 properties");
      VkPhysicalDeviceIDProperties identity{};
      identity.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
      VkPhysicalDeviceProperties2 properties{};
      properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
      properties.pNext = &identity;
      properties2(gpu, &properties);
      if (properties.properties.apiVersion < VK_API_VERSION_1_1)
        throw std::runtime_error("DXGI sharing requires a Vulkan 1.1 device");
      const auto image_properties =
          reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
              get(instance, "vkGetPhysicalDeviceImageFormatProperties2"));
      if (!image_properties)
        throw std::runtime_error(
            "DXGI shared-image capability query unavailable");
      VkPhysicalDeviceExternalImageFormatInfo external{};
      external.sType =
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
      external.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
      VkPhysicalDeviceImageFormatInfo2 query{};
      query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
      query.pNext = &external;
      query.format = VK_FORMAT_B8G8R8A8_UNORM;
      query.type = VK_IMAGE_TYPE_2D;
      query.tiling = VK_IMAGE_TILING_OPTIMAL;
      query.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                    VK_IMAGE_USAGE_SAMPLED_BIT |
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      VkExternalImageFormatProperties shared_properties{};
      shared_properties.sType =
          VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
      VkImageFormatProperties2 limits{};
      limits.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
      limits.pNext = &shared_properties;
      check(image_properties(gpu, &query, &limits),
            "query DXGI shared-image support");
      if (!(shared_properties.externalMemoryProperties.externalMemoryFeatures &
            VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))
        throw std::runtime_error("GPU cannot import a DXGI shared texture");
      VkFormatProperties format_properties{};
      f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_B8G8R8A8_UNORM,
                                            &format_properties);
      if (!(format_properties.optimalTilingFeatures &
            VK_FORMAT_FEATURE_BLIT_DST_BIT))
        throw std::runtime_error("GPU cannot blit into a DXGI shared texture");
      dxgi.attach(device, identity, family, f.vkGetDeviceProcAddr,
                  limits.imageFormatProperties.maxExtent);
      presentable = true;
      MW3_LOG(
          I,
          "Presentation bridge: Vulkan/DXGI on %s; adapter LUID matched\n",
          device_name.c_str());
    }
    if (probe) {
      if (presentable) {
        windowSurface = probe;
        presentWindow = forPresent;
      } else {
        if (surface_source.create) {
          dropSurface();
          throw std::runtime_error(
              "The Vulkan device cannot create an SDL swapchain");
        }
        f.vkDestroySurfaceKHR(instance, probe, nullptr);
      }
    }
    VkCommandPoolCreateInfo cpi{};
    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.queueFamilyIndex = family;
    check(f.vkCreateCommandPool(device, &cpi, nullptr, &commandPool),
          "command pool");
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = commandPool;
    cai.commandBufferCount = 1;
    check(f.vkAllocateCommandBuffers(device, &cai, &cmd), "command buffer");
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    check(f.vkCreateFence(device, &fci, nullptr, &fence), "fence");
    if (profile_gpu) {
      VkPhysicalDeviceProperties properties{};
      f.vkGetPhysicalDeviceProperties(gpu, &properties);
      unsigned count = 0;
      f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
      std::vector<VkQueueFamilyProperties> queues(count);
      f.vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, queues.data());
      profile_timestamp_bits = queues.at(family).timestampValidBits;
      profile_timestamp_period = properties.limits.timestampPeriod;
      if (!profile_timestamp_bits || profile_timestamp_bits > 64 ||
          !(profile_timestamp_period > 0))
        throw std::runtime_error(
            "GPU scene timestamp profiling is unsupported");
      VkQueryPoolCreateInfo query{};
      query.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
      query.queryType = VK_QUERY_TYPE_TIMESTAMP;
      query.queryCount = 2;
      check(f.vkCreateQueryPool(device, &query, nullptr, &profile_queries),
            "scene timestamp query pool");
    }
    if (cc_mw3_re::frame_trace::is_enabled()) {
      const trace::VkFrameTrace::Dispatch trace_dispatch{
          f.vkCreateQueryPool, f.vkDestroyQueryPool, f.vkGetQueryPoolResults,
          f.vkCmdResetQueryPool, f.vkCmdWriteTimestamp};
      vk_trace_.init_device(device, f.vkGetDeviceProcAddr, trace_dispatch,
                            selected_timestamp_valid_bits,
                            selected_timestamp_period);
    }
    const VkDescriptorSetLayoutBinding bindings[scene_texture_bindings]{
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
         VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        // Unused since coverage replay was removed. Keep binding 1 so the set
        // layout used by every 100% pipeline stays unchanged.
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
         VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
         VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    li.bindingCount = scene_texture_bindings;
    li.pBindings = bindings;
    check(f.vkCreateDescriptorSetLayout(device, &li, nullptr, &setLayout),
          "descriptor set layout");
    VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT |
                               VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(TlPush)};
    create_soft_edge_set();
    const std::array<VkDescriptorSetLayout, 2> unlitSets{setLayout, softDepthSetLayout};
    VkPipelineLayoutCreateInfo pli{};
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 2;
    pli.pSetLayouts = unlitSets.data();
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    check(f.vkCreatePipelineLayout(device, &pli, nullptr, &pipelineLayout),
          "pipeline layout");
    if (gpu_models()) {
      VkPhysicalDeviceProperties p{};
      f.vkGetPhysicalDeviceProperties(gpu, &p);
      skinRange = p.limits.maxStorageBufferRange;
      if (p.limits.maxPerStageDescriptorStorageBuffers < 2 ||
          p.limits.maxDescriptorSetStorageBuffers < 3)
        throw std::runtime_error("GPU cannot provide the prepared skinning storage contract");
      if (p.limits.maxPushConstantsSize < sizeof(ModelPush) ||
          p.limits.maxVertexInputAttributes < 3 ||
          p.limits.maxVertexInputBindingStride < sizeof(ModelVertex))
        throw std::runtime_error(
            "GPU cannot provide the model vertex/push contract");
      VkPushConstantRange mr{VK_SHADER_STAGE_VERTEX_BIT |
                                 VK_SHADER_STAGE_FRAGMENT_BIT,
                             0, sizeof(ModelPush)};
      pli.pPushConstantRanges = &mr;
      std::array<VkDescriptorSetLayout, 3> sets{setLayout, VK_NULL_HANDLE,
                                                VK_NULL_HANDLE};
      if (lighting_settings.enabled) {
        sunStride = (sizeof(mw34::sun::Uniform) +
                     p.limits.minUniformBufferOffsetAlignment - 1) /
                    p.limits.minUniformBufferOffsetAlignment *
                    p.limits.minUniformBufferOffsetAlignment;
        if (p.limits.maxUniformBufferRange <
            std::max(sizeof(mw34::sun::Uniform),
                     sizeof(mw34::effects::Uniform)))
          throw std::runtime_error("Sun uniform range unavailable");
        const std::array<VkDescriptorSetLayoutBinding, 8> sb{
            {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
              VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
             {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
              nullptr},
             {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
             {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
              nullptr},
             {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
             // Soft sprite edges (#892): campaign haze sends blended sprites
             // down the lit path, so the lit shader reads the depth copy too.
             {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
              nullptr},
             {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
             {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}}};
        VkDescriptorSetLayoutCreateInfo si{};
        si.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        si.bindingCount = unsigned(sb.size());
        si.pBindings = sb.data();
        check(
            f.vkCreateDescriptorSetLayout(device, &si, nullptr, &sunSetLayout),
            "sun descriptor layout");
        if (p.limits.maxPerStageDescriptorSamplers < 7 ||
            p.limits.maxPerStageDescriptorSampledImages < 7 ||
            p.limits.maxDescriptorSetSamplers < 7 ||
            p.limits.maxDescriptorSetSampledImages < 7)
          throw std::runtime_error("GPU cannot provide the normal/height descriptor contract");
        const std::array<VkDescriptorSetLayoutBinding, 2> nb{{
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
             VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
             VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}}};
        VkDescriptorSetLayoutCreateInfo ni{};
        ni.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ni.bindingCount = unsigned(nb.size());
        ni.pBindings = nb.data();
        check(f.vkCreateDescriptorSetLayout(device, &ni, nullptr,
                                            &normalSetLayout),
              "normal descriptor layout");
        sets[1] = sunSetLayout;
        sets[2] = normalSetLayout;
        pli.setLayoutCount = 3;
        pli.pSetLayouts = sets.data();
        const auto &sun = lighting_settings;
        MW3_LOG(
            I,
            "Per-pixel lighting: world +Y up, azimuth %.3f elevation %.3f "
            "strength %.3f ambient %.3f\n",
            double(sun.azimuth), double(sun.elevation), double(sun.strength),
            double(sun.ambient));
      }
      check(f.vkCreatePipelineLayout(device, &pli, nullptr, &modelLayout),
            "model pipeline layout");
    }
    auto module = [&](const std::uint32_t *code, size_t bytes) {
      VkShaderModuleCreateInfo mi{};
      mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      mi.codeSize = bytes;
      mi.pCode = code;
      VkShaderModule m{};
      check(f.vkCreateShaderModule(device, &mi, nullptr, &m), "shader module");
      return m;
    };
    vert = module(d3d_scene_vert_spv, sizeof(d3d_scene_vert_spv));
    if (screen_2d_rounding_supported(screen_2d_float_controls_))
      screen2dVert = module(screen_2d_vert_spv, sizeof(screen_2d_vert_spv));
    frag = module(d3d_scene_frag_spv, sizeof(d3d_scene_frag_spv));
    softFrag = module(soft_scene_frag_spv, sizeof(soft_scene_frag_spv));
    if (gpu_models()) {
      modelVert = module(model_scene_vert_spv, sizeof(model_scene_vert_spv));
      worldVert = module(world_scene_vert_spv, sizeof(world_scene_vert_spv));
    }
    if (use_native_geometry)
        nativeTransparentVert =
            module(native_transparent_vert_spv, sizeof(native_transparent_vert_spv));
    if (lighting_settings.enabled) {
      if (!gpu_models())
        throw std::runtime_error("Sun prototype requires GPU geometry");
      sunWorldVert = module(sun_world_vert_spv, sizeof(sun_world_vert_spv));
      sunModelVert = module(sun_model_vert_spv, sizeof(sun_model_vert_spv));
      if (use_native_geometry)
        nativeGeometryVert =
            module(native_geometry_vert_spv, sizeof(native_geometry_vert_spv));
      sunTlVert = module(sun_tl_vert_spv, sizeof(sun_tl_vert_spv));
      sunFrag = module(effect_scene_frag_spv, sizeof(effect_scene_frag_spv));
      if (lighting_settings.shadows)
        shadowVert = module(sun_shadow_vert_spv, sizeof(sun_shadow_vert_spv));
    }
    std::array<VkAttachmentDescription, 2> at{};
    at[0].format =
        rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16;
    at[1].format = VK_FORMAT_D32_SFLOAT;
    for (auto &a : at) {
      a.samples = VK_SAMPLE_COUNT_1_BIT;
      a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    at[0].initialLayout = at[0].finalLayout =
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    at[1].initialLayout = at[1].finalLayout =
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference cr{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        dr{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp{};
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = 1;
    sp.pColorAttachments = &cr;
    sp.pDepthStencilAttachment = &dr;
    VkRenderPassCreateInfo rpi{};
    rpi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpi.attachmentCount = 2;
    rpi.pAttachments = at.data();
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sp;
    check(f.vkCreateRenderPass(device, &rpi, nullptr, &renderPass),
          "render pass");
    if (lighting_settings.enabled) {
      init_shadow();
      init_fixture_shadow();
      const auto &sun = lighting_settings;
      MW3_LOG(
          I,
          "Sun colour %.3f %.3f %.3f, ambient tint %.3f %.3f %.3f; sky tint "
          "%.3f %.3f %.3f (%s), haze %s %.3f %.3f %.3f\n",
          sun.color[0], sun.color[1], sun.color[2], sun.ambient_color[0],
          sun.ambient_color[1], sun.ambient_color[2], sun.sky_tint[0],
          sun.sky_tint[1], sun.sky_tint[2],
          sun.sky_manual ? "manual" : (sun.sky_active ? "auto" : "off"),
          sun.haze_manual ? "colour" : (sun.haze_active ? "auto scale" : "off"),
          sun.haze_manual ? sun.haze_color[0] : sun.haze_scale[0],
          sun.haze_manual ? sun.haze_color[1] : sun.haze_scale[1],
          sun.haze_manual ? sun.haze_color[2] : sun.haze_scale[2]);
    }
    if (world_filter_enabled())
      init_quality();
    if (bridge_config.canopy_drops)
      init_canopy();
    const auto grid = sample_grid();
    const char *aa_name = "AA off";
    if (fxaa_enabled())
      aa_name = "FXAA (native resolution)";
    else if (grid.y == 2)
      aa_name = "4-sample SSAA";
    else if (grid.x == 2)
      aa_name = "2-sample SSAA";
    if (fxaa_enabled() || anisotropy() > 1 || grid.x > 1 ||
        bridge_config.draw_distance != zcls::kDefaultVisualFar)
      MW3_LOG(
          I,
          "Remaster quality: %s, %ux AF, samplerAnisotropy %u, draw distance %u "
          "(fog start %.0f), GPU %s\n",
          aa_name, anisotropy(), enabled.samplerAnisotropy,
          bridge_config.draw_distance,
          static_cast<double>(zcls::fog_start_for_view_distance(
              static_cast<float>(bridge_config.draw_distance))),
          device_name.c_str());
    if (bridge_config.seh_log) {
      VkPhysicalDeviceProperties diagnostic_props{};
      f.vkGetPhysicalDeviceProperties(gpu, &diagnostic_props);
      std::uint64_t local_bytes = 0;
      for (unsigned i = 0; i < memory.memoryHeapCount; ++i)
        if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
          local_bytes += memory.memoryHeaps[i].size;
      MW3_LOG(I,
                   "Playtest GPU: vendor=%04x device=%04x driver_raw=%08x "
                   "vulkan_api=%08x device_local_heap_MiB=%llu\n",
                   diagnostic_props.vendorID, diagnostic_props.deviceID,
                   diagnostic_props.driverVersion, diagnostic_props.apiVersion,
                   (unsigned long long)(local_bytes / 1048576));
    }
    print_renderer_header_once();
    pool(256);
    // 1x1 opaque white texture for draws without a texture (D3DTA_TEXTURE then
    // reads 1.0).
    create(white, 1, 1, TextureSource::guest, mw34::texture_staging::Pack16::none, false);
    create(flatNormal, 1, 1, TextureSource::normal, mw34::texture_staging::Pack16::none, false);
    ensure(texUpload, 8, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const std::uint32_t one = 0xffffffffu;
    const std::uint32_t flat_norm = 0xffff8080u;
    std::memcpy(texUpload.mapped, &one, 4);
    std::memcpy(static_cast<char *>(texUpload.mapped) + 4, &flat_norm, 4);
    {
      cc_mw3_re::frame_trace::ScopedEvent aux_scope(
          cc_mw3_re::frame_trace::EventKind::Scope, false,
          cc_mw3_re::frame_trace::active_recorder(), trace::kVkScopeAuxInit, 0u);
      trace::VkFrameTrace::ScopedRecord init_trace(
          vk_trace_, trace::Stream::Scene, trace::SubmissionKind::AuxInit);
      check(f.vkResetCommandPool(device, commandPool, 0), "reset command pool");
      VkCommandBufferBeginInfo bi{};
      bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      check(f.vkBeginCommandBuffer(cmd, &bi), "begin");
      init_trace.on_cmd_began(cmd);
      barrier(white.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(flatNormal.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      copyIn(texUpload.buffer, 0, white.image, 1, 1, VK_IMAGE_ASPECT_COLOR_BIT);
      copyIn(texUpload.buffer, 4, flatNormal.image, 1, 1,
             VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      barrier(flatNormal.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      if (shadowImage)
        barrier(shadowImage, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
      if (fixtureShadowImage)
        barrier(fixtureShadowImage, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
      init_trace.on_before_cmd_end(cmd);
      const VkResult init_end_r = f.vkEndCommandBuffer(cmd);
      init_trace.on_cmd_ended(init_end_r);
      check(init_end_r, "end");
      VkSubmitInfo si{};
      si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      si.commandBufferCount = 1;
      si.pCommandBuffers = &cmd;
      check(init_trace.submit([&] {
              return f.vkQueueSubmit(queue, 1, &si, fence);
            }),
            "submit");
      check(vk_trace_.wait_fence(
                trace::Stream::Scene, trace::WaitKind::AuxFenceWait, [&] {
                  return f.vkWaitForFences(device, 1, &fence, VK_TRUE,
                                           10000000000ULL);
                }),
            "wait");
      vk_trace_.collect_completed(trace::Stream::Scene);
    }
    white.valid = true;
    flatNormal.valid = true;
    native_alpha_ready_.store(false);
    if (native_alpha_available() && (bridge_config.geometry == "partial" || bridge_config.geometry == "gpu")) {
      try {
        ensure_native_alpha_draw_modules();
        ensure_native_alpha_batch_pipeline();
        native_alpha_ready_.store(true);
      } catch (const std::exception &error) {
        if (nativeAlphaVert)
          f.vkDestroyShaderModule(device, nativeAlphaVert, nullptr);
        if (sunNativeAlphaVert)
          f.vkDestroyShaderModule(device, sunNativeAlphaVert, nullptr);
        nativeAlphaVert = sunNativeAlphaVert = VK_NULL_HANDLE;
        // Admission must see the counted native route before any model is queued.
        MW3_LOG(W, "Native alpha unavailable: %s; retaining CPU model admission\n", error.what());
      }
    }
  }
  unsigned type(VkMemoryRequirements r, VkMemoryPropertyFlags flags) {
    for (unsigned i = 0; i < memory.memoryTypeCount; ++i)
      if ((r.memoryTypeBits & (1U << i)) &&
          (memory.memoryTypes[i].propertyFlags & flags) == flags)
        return i;
    throw std::runtime_error(
        "Vulkan scene renderer: required memory type unavailable");
  }
  bool has_type(VkMemoryRequirements r, VkMemoryPropertyFlags flags) const {
    for (unsigned i = 0; i < memory.memoryTypeCount; ++i)
      if ((r.memoryTypeBits & (1U << i)) &&
          (memory.memoryTypes[i].propertyFlags & flags) == flags)
        return true;
    return false;
  }
  // Memory the CPU can write directly, without explicit flushes.
  static bool cpu_reachable(VkMemoryPropertyFlags flags) {
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // These AMD types may only be used with a device feature we don't enable.
    const VkMemoryPropertyFlags needs_feature = VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD |
                                                VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;
    return (flags & visible) == visible && !(flags & needs_feature);
  }
  // Allocates a working buffer's memory. #1214: when the preferred heap was full
  // during play, the failure ended the game. Now any other heap the CPU can reach
  // is used instead: slower to use, but the frame is still drawn. The buffer stays
  // there until it has to grow. Nothing is freed here, because callers may already
  // be recording this frame's commands.
  void allocate_working_memory(const VkMemoryRequirements &requirements,
                               VkMemoryAllocateInfo &allocation, VkDeviceMemory &output) {
    const auto allocate_preferred = [&] {
      if (!preload_active_ &&
          take_play_fault(preload_fault_.fail_next_working_buffer_allocations))
        return static_cast<VkResult>(preload_fault_.injected_result);
      return allocate_memory(device, &allocation, nullptr, &output);
    };
    VkResult result = allocate_preferred();
    const bool heap_is_full =
        result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY;
    if (heap_is_full && !preload_active_) {
      note_allocation_failure("working buffer", allocation.allocationSize);
      const unsigned full_heap = memory.memoryTypes[allocation.memoryTypeIndex].heapIndex;
      for (unsigned i = 0; i < memory.memoryTypeCount && result != VK_SUCCESS; ++i) {
        const bool allowed = (requirements.memoryTypeBits & (1U << i)) != 0;
        if (!allowed || !cpu_reachable(memory.memoryTypes[i].propertyFlags) ||
            memory.memoryTypes[i].heapIndex == full_heap)
          continue;
        allocation.memoryTypeIndex = i;
        result = allocate_memory(device, &allocation, nullptr, &output);
      }
    }
    check_allocation(result, "buffer memory");
  }
  // Grow-only staging allocation. Callers must finish earlier uses before
  // growth destroys the old buffer. Reuse assumes the buffer keeps its original
  // usage role.
  void ensure(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage,
              bool reserve_hint = true) {
    if (b.buffer && b.size >= size)
      return;
    const VkDeviceSize requested = size;
    if (b.buffer && bridge_config.buffer_reserve && reserve_hint)
      size = mw34::allocation::stream_capacity(size);
    if (b.buffer && bridge_config.buffer_growth_trace)
      MW3_LOG(I,
                   "Buffer growth: present=%llu previous=%llu requested=%llu capacity=%llu\n",
                   (unsigned long long)(presents + 1), (unsigned long long)b.size,
                   (unsigned long long)requested,
                   (unsigned long long)size);
    // Lazy callers already settle earlier uses and refill this buffer. Preserve
    // their original peak memory requirement; only optional warmup keeps the
    // old allocation available when its replacement cannot be admitted.
    if (!preload_active_)
      destroy_buffer(b);
    Buffer replacement{};
    try {
      VkBufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      info.size = size;
      info.usage = usage;
      check_allocation(f.vkCreateBuffer(device, &info, nullptr, &replacement.buffer), "buffer");
      VkMemoryRequirements requirements{};
      f.vkGetBufferMemoryRequirements(device, replacement.buffer, &requirements);
      VkMemoryAllocateInfo allocation{};
      allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      allocation.allocationSize = requirements.size;
      const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      allocation.memoryTypeIndex =
          (usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT) &&
                  has_type(requirements, visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
              ? type(requirements, visible | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
              : type(requirements, visible);
      allocate_working_memory(requirements, allocation, replacement.memory);
      check_allocation(f.vkBindBufferMemory(device, replacement.buffer, replacement.memory, 0),
                       "bind buffer");
      check_allocation(f.vkMapMemory(device, replacement.memory, 0, VK_WHOLE_SIZE, 0,
                                     &replacement.mapped), "map buffer");
      replacement.size = size;
    } catch (const PreloadAllocationFailure &) {
      destroy_buffer(replacement);
      if (!preload_active_ && size != requested) {
        ensure(b, requested, usage, false);
        return;
      }
      throw;
    } catch (...) {
      destroy_buffer(replacement);
      throw;
    }
    destroy_buffer(b);
    b = replacement;
  }
  // GPU-only grow-only storage. Diagnostic CPU access uses a separate staging buffer.
  void ensure_device_buffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage,
              bool reserve_hint = false) {
    if (b.buffer && b.size >= size)
      return;
    const VkDeviceSize requested = size;
    if (b.buffer && bridge_config.buffer_reserve && reserve_hint)
      size = mw34::allocation::stream_capacity(size);
    if (b.buffer && bridge_config.buffer_growth_trace)
      MW3_LOG(I,
                   "Buffer growth: present=%llu previous=%llu requested=%llu capacity=%llu\n",
                   (unsigned long long)(presents + 1), (unsigned long long)b.size,
                   (unsigned long long)requested,
                   (unsigned long long)size);
    // Lazy callers already settle earlier uses and refill this buffer. Preserve
    // their original peak memory requirement; only optional warmup keeps the
    // old allocation available when its replacement cannot be admitted.
    if (!preload_active_)
      destroy_buffer(b);
    Buffer replacement{};
    try {
      VkBufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      info.size = size;
      info.usage = usage;
      check_allocation(f.vkCreateBuffer(device, &info, nullptr, &replacement.buffer), "buffer");
      VkMemoryRequirements requirements{};
      f.vkGetBufferMemoryRequirements(device, replacement.buffer, &requirements);
      VkMemoryAllocateInfo allocation{};
      allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      allocation.allocationSize = requirements.size;
      const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      allocation.memoryTypeIndex = has_type(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                                       ? type(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                                       : type(requirements, visible);
      allocate_working_memory(requirements, allocation, replacement.memory);
      replacement.device_local =
          (memory.memoryTypes[allocation.memoryTypeIndex].propertyFlags &
           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
      check_allocation(f.vkBindBufferMemory(device, replacement.buffer, replacement.memory, 0),
                       "bind buffer");
      replacement.size = size;
    } catch (const PreloadAllocationFailure &) {
      destroy_buffer(replacement);
      if (!preload_active_ && size != requested) {
        ensure_device_buffer(b, requested, usage, false);
        return;
      }
      throw;
    } catch (...) {
      destroy_buffer(replacement);
      throw;
    }
    destroy_buffer(b);
    b = replacement;
  }
  // A cached immutable device-local model buffer and its one-time upload.
  ModelBuffer &model_buffer(const ModelGeometry &g, bool shared_staging = false) {
    if (g.vertices.empty() ||
        (g.indices.empty()
             ? (g.vertices.size() > 65535 || g.vertices.size() % 3)
             : (g.vertices.size() > 1000000 || g.indices.size() > 6000000 ||
                g.indices.size() % 3)))
      throw std::runtime_error("GPU model geometry size mismatch");
    auto &b = model_buffers[g.key];
    if (b.local.buffer) {
      if (b.hash != g.hash || b.count != g.vertices.size() ||
          b.index_count != g.indices.size())
        throw std::runtime_error("GPU model geometry identity changed");
      return b;
    }
    try {
      if (!g.bone_indices.empty() && g.bone_indices.size() != g.vertices.size())
        throw std::runtime_error("Prepared geometry bone count mismatch");
      const VkDeviceSize vertex_bytes = VkDeviceSize(g.vertices.size()) * sizeof(ModelVertex);
      const VkDeviceSize bytes = vertex_bytes + g.bone_indices.size() * sizeof(std::uint32_t);
      if (!shared_staging) {
        ensure(b.staging, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        std::memcpy(b.staging.mapped, g.vertices.data(), size_t(vertex_bytes));
        if (!g.bone_indices.empty())
          std::memcpy(static_cast<unsigned char *>(b.staging.mapped) + vertex_bytes,
                      g.bone_indices.data(), g.bone_indices.size() * sizeof(std::uint32_t));
      }
      VkBufferCreateInfo ci{};
      ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      ci.size = bytes;
      ci.usage =
          VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
          (g.bone_indices.empty() ? 0U : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
      check_allocation(f.vkCreateBuffer(device, &ci, nullptr, &b.local.buffer),
            "model vertex buffer");
      VkMemoryRequirements r{};
      f.vkGetBufferMemoryRequirements(device, b.local.buffer, &r);
      VkMemoryAllocateInfo ai{};
      ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ai.allocationSize = r.size;
      ai.memoryTypeIndex = type(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      allocate_preload_resource(r, ai.memoryTypeIndex, VK_NULL_HANDLE, b.local.buffer,
                                b.local.memory, b.local.memory_offset);
      b.local.memory_size = r.size;
      b.local.memory_alignment = r.alignment;
      check_allocation(f.vkBindBufferMemory(device, b.local.buffer, b.local.memory,
                                           b.local.memory_offset),
            "bind model vertex memory");
      b.local.size = bytes;
      b.hash = g.hash;
      b.count = unsigned(g.vertices.size());
      b.index_count = unsigned(g.indices.size());
      b.source = g.source;
      if (!g.indices.empty()) {
        for (auto index : g.indices)
          if (index >= g.vertices.size())
            throw std::runtime_error("GPU geometry index outside vertices");
        const VkDeviceSize index_bytes = g.indices.size() * sizeof(std::uint32_t);
        if (!shared_staging) {
          ensure(b.index_staging, index_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
          std::memcpy(b.index_staging.mapped, g.indices.data(), size_t(index_bytes));
        }
        ci.size = index_bytes;
        ci.usage =
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        check_allocation(f.vkCreateBuffer(device, &ci, nullptr, &b.indices.buffer),
              "model index buffer");
        f.vkGetBufferMemoryRequirements(device, b.indices.buffer, &r);
        ai.allocationSize = r.size;
        ai.memoryTypeIndex = type(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        allocate_preload_resource(r, ai.memoryTypeIndex, VK_NULL_HANDLE, b.indices.buffer,
                                  b.indices.memory, b.indices.memory_offset);
        b.indices.memory_size = r.size;
        b.indices.memory_alignment = r.alignment;
        check_allocation(f.vkBindBufferMemory(device, b.indices.buffer, b.indices.memory,
                                             b.indices.memory_offset),
              "bind model indices");
        b.indices.size = index_bytes;
      }
      return b;
    } catch (...) {
      discard_model_buffer(g.key);
      throw;
    }
  }
  // Transfer-only images need no view. Sampled/attachment images receive a view
  // spanning every requested mip; initial contents and layout remain undefined.
  void image(VkImage &img, VkDeviceMemory &mem, VkImageView &view, unsigned w,
             unsigned h, VkFormat format, VkImageUsageFlags usage,
             VkImageAspectFlags aspect, unsigned levels = 1, Tex *preload_texture = nullptr,
             TargetFaultKind fault_kind = TargetFaultKind::none,
             bool optional_upload = true) {
    TargetFailureRecord snapshot{};
    if (fault_kind != TargetFaultKind::none)
      snapshot = make_target_failure_snapshot(fault_kind, "image", w, h, false, 0, false, 0);
    auto cleanup = [&]() noexcept {
      if (view)
        f.vkDestroyImageView(device, view, nullptr);
      if (img)
        f.vkDestroyImage(device, img, nullptr);
      if (mem)
        release_memory(device, mem, nullptr);
      img = {};
      mem = {};
      view = {};
    };
    try {
      VkImageCreateInfo ii{};
      ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      ii.imageType = VK_IMAGE_TYPE_2D;
      ii.format = format;
      ii.extent = {w, h, 1};
      ii.mipLevels = levels;
      ii.arrayLayers = 1;
      ii.samples = VK_SAMPLE_COUNT_1_BIT;
      ii.tiling = VK_IMAGE_TILING_OPTIMAL;
      ii.usage = usage;
      check_allocation(f.vkCreateImage(device, &ii, nullptr, &img), "image");
      VkMemoryRequirements r{};
      f.vkGetImageMemoryRequirements(device, img, &r);
      VkMemoryAllocateInfo ai{};
      ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ai.allocationSize = r.size;
      ai.memoryTypeIndex = type(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      VkDeviceSize memory_offset = 0;
      if (preload_texture) {
        allocate_preload_resource(r, ai.memoryTypeIndex, img, VK_NULL_HANDLE, mem, memory_offset,
                                  optional_upload);
        preload_texture->memory_offset = memory_offset;
        preload_texture->memory_size = r.size;
        preload_texture->memory_alignment = r.alignment;
      } else {
        const unsigned heap = memory.memoryTypes[ai.memoryTypeIndex].heapIndex;
        const bool device_local =
            (memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
        if (fault_kind != TargetFaultKind::none) {
          snapshot = make_target_failure_snapshot(fault_kind, "image memory", w, h, true, heap,
                                                  true, r.size);
          log_target_allocation(fault_kind, w, h, r.size, heap, snapshot.effective_budget_bytes);
        }
        struct PendingReservation {
          HeapReservationLedger &ledger;
          unsigned heap;
          std::uint64_t bytes;
          bool active{};
          PendingReservation(HeapReservationLedger &owner, unsigned index, std::uint64_t size)
              : ledger(owner), heap(index), bytes(size) {}
          PendingReservation(const PendingReservation &) = delete;
          PendingReservation &operator=(const PendingReservation &) = delete;
          void consume() noexcept {
            if (active) {
              ledger.consume(heap, bytes);
              active = false;
            }
          }
          ~PendingReservation() {
            if (active)
              ledger.cancel(heap, bytes);
          }
        } pending(pending_heap_reservations_, heap, r.size);
        if (device_local && fault_kind != TargetFaultKind::none) {
          if (!pending_heap_reservations_.reserve(heap, r.size))
            check_allocation(VK_ERROR_OUT_OF_DEVICE_MEMORY,
                             target_fault_kind_name(fault_kind));
          pending.active = true;
        }
        if (fault_kind != TargetFaultKind::none &&
            preload_fault_.fail_target_kind == fault_kind &&
            take_play_fault(preload_fault_.fail_next_target_allocations)) {
          if (device_local && r.size && pending_heap_reservations_.pending_bytes(heap) >= r.size)
            ++reserved_target_faults_;
          check_allocation(static_cast<VkResult>(preload_fault_.injected_result),
                           target_fault_kind_name(fault_kind));
        }
        check_allocation(allocate_memory(device, &ai, nullptr, &mem), "image memory");
        pending.consume();
        if (fault_kind != TargetFaultKind::none)
          ++target_allocation_count_;
      }
      if (snapshot.valid)
        snapshot.operation = "bind image";
      check_allocation(f.vkBindImageMemory(device, img, mem, memory_offset), "bind image");
      if (!(usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                     VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)))
        return;
      VkImageViewCreateInfo vi{};
      vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      vi.image = img;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format = format;
      vi.subresourceRange = {aspect, 0, levels, 0, 1};
      if (snapshot.valid)
        snapshot.operation = "image view";
      check_allocation(f.vkCreateImageView(device, &vi, nullptr, &view), "image view");
    } catch (const PreloadAllocationFailure &failure) {
      if (snapshot.valid) {
        last_target_failure_ = snapshot;
        last_target_failure_.vk_result = failure.result;
      }
      cleanup();
      throw;
    } catch (...) {
      cleanup();
      throw;
    }
  }
  void create(Tex &t, unsigned w, unsigned h, TextureSource source,
              mw34::texture_staging::Pack16 pack = mw34::texture_staging::Pack16::none,
              bool optional_upload = true) {
    t.source = source;
    t.pack = pack;
    t.levels = 1;
    t.last_used_frame = render_frame_;
    if (anisotropy() > 1)
      for (unsigned n = std::max(w, h); n > 1; n >>= 1)
        ++t.levels;
    image(t.image, t.memory, t.view, w, h, format_for(pack),
          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
              VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, t.levels, &t, TargetFaultKind::none, optional_upload);
    t.width = w;
    t.height = h;
    t.valid = false;
    t.hash = 0;
  }
  void destroy(Tex &t) {
    if (t.image)
      wait_spare_slots_before_destroy();
    if (t.view)
      f.vkDestroyImageView(device, t.view, nullptr);
    if (t.image)
      f.vkDestroyImage(device, t.image, nullptr);
    if (t.memory)
      release_memory(device, t.memory, nullptr);
    t = {};
  }
  // Target replacement stages the complete candidate before touching live
  // targets or descriptors, then drains the device and swaps atomically.
  // A matching prebuilt mission set swaps in directly, and switching back to
  // menus parks an active prepared mission set for reuse.
  MissionTargetPrepResult target_transaction(unsigned w, unsigned h, bool frontend,
                                             const MissionTargetConfig &config,
                                             bool prepare_mission, bool return_on_oom) {
    if (!w || !h)
      throw std::runtime_error("Vulkan scene renderer: target requires nonzero dimensions");
    if (!device)
      init();
    settle();
    const bool require_mission =
        !frontend && (prepare_mission || active_mission_targets_ ||
                      retained_mission_targets_.has_value() ||
                      speculative_mission_targets_.has_value());
    MissionTargetConfig effective_config = config;
    if (require_mission) {
      const bool want_flare_sky =
          config.flare_sky ||
          (active_mission_targets_ && active_mission_config_.flare_sky) ||
          (retained_mission_targets_ && retained_mission_targets_->mission_config.flare_sky) ||
          (speculative_mission_targets_ &&
           speculative_mission_targets_->mission_config.flare_sky) ||
          flare_sky_requested_;
      effective_config.flare_sky = effective_config.lens_flare && want_flare_sky;
    }
    const bool use_speculative =
        !frontend && speculative_mission_targets_ &&
        mission_config_matches_for_swap(*speculative_mission_targets_, w, h, effective_config);
    const bool use_retained =
        !frontend && !use_speculative && retained_mission_targets_ &&
        mission_config_matches_for_swap(*retained_mission_targets_, w, h, effective_config);
    if (use_speculative || use_retained) {
      if (!warm_target_descriptors_with_retry("mission target swap", w, h, return_on_oom))
        return MissionTargetPrepResult::out_of_device_memory;
      (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                       [&] { return f.vkDeviceWaitIdle(device); });
      invalidate_camera_history(mw34::temporal::Reset::transition);
      TargetSet next = std::move(use_speculative ? *speculative_mission_targets_
                                                 : *retained_mission_targets_);
      if (use_speculative)
        speculative_mission_targets_.reset();
      else
        retained_mission_targets_.reset();
      swap_target_set(next);
      reset_zoom_flare_depth();
      flare_history_ready_ = false;
      commit_target_descriptors();
      destroy_target_set(next);
      // Handoff succeeded: release any remaining parked or speculative set.
      if (retained_mission_targets_) {
        destroy_target_set(*retained_mission_targets_);
        retained_mission_targets_.reset();
      }
      if (speculative_mission_targets_) {
        destroy_target_set(*speculative_mission_targets_);
        speculative_mission_targets_.reset();
      }
      mission_heap_budget_active_ = true;
      ++target_generation_;
      MW3_LOG(I,
              "Mission target swap: extent %ux%u, raster %ux%u, generation %llu\n",
              width, height, rw, rh,
              static_cast<unsigned long long>(target_generation_));
      log_zoom_vram_stats("mission_swap");
      return MissionTargetPrepResult::ready;
    }
    ScopedTargetSet candidate{*this};
    if (!stage_target_set_with_retry(candidate, w, h, frontend, require_mission, effective_config,
                                     return_on_oom))
      return MissionTargetPrepResult::out_of_device_memory;
    (void)vk_trace_.wait_device_idle(trace::WaitKind::DeviceWaitIdleTargetResize,
                                     [&] { return f.vkDeviceWaitIdle(device); });
    invalidate_camera_history(mw34::temporal::Reset::transition);
    const bool keep_active_mission =
        frontend && active_mission_targets_ && !retained_mission_targets_;
    swap_target_set(candidate.set);
    reset_zoom_flare_depth();
    flare_history_ready_ = false;
    commit_target_descriptors();
    if (keep_active_mission) {
      if (retained_mission_targets_) {
        destroy_target_set(*retained_mission_targets_);
        retained_mission_targets_.reset();
      }
      retained_mission_targets_.emplace(std::move(candidate.set));
      mission_heap_budget_active_ = true;
    } else {
      destroy_target_set(candidate.set);
      if (!frontend && active_mission_targets_) {
        if (retained_mission_targets_) {
          destroy_target_set(*retained_mission_targets_);
          retained_mission_targets_.reset();
        }
        if (speculative_mission_targets_) {
          destroy_target_set(*speculative_mission_targets_);
          speculative_mission_targets_.reset();
        }
      }
      mission_heap_budget_active_ =
          active_mission_targets_ || retained_mission_targets_.has_value() ||
          speculative_mission_targets_.has_value();
    }
    ++target_generation_;
    return MissionTargetPrepResult::ready;
  }
  void target(unsigned w, unsigned h, bool frontend) {
    const auto config = mission_target_config(false);
    (void)target_transaction(w, h, frontend, config, false, false);
  }
  void pool(unsigned n) {
    if (n > (UINT32_MAX - 3U) / 9U)
      throw std::runtime_error("Skinned descriptor pool arithmetic overflow");
    const auto counts = material_descriptor_counts(n);
    if (descriptorPool)
      f.vkDestroyDescriptorPool(device, descriptorPool, nullptr);
    const std::array<VkDescriptorPoolSize, 4> ps{
        // One more sampler for the sun set's soft-edge depth copy (#892).
        {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, counts[0] + 4 * n + 1},
         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, n + 1},
         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n + 1},
         {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * (n + 1)}}};
    VkDescriptorPoolCreateInfo pi{};
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = counts[1] + n;
    pi.poolSizeCount = lighting_settings.enabled ? 4 : 1;
    pi.pPoolSizes = ps.data();
    check(f.vkCreateDescriptorPool(device, &pi, nullptr, &descriptorPool),
          "descriptor pool");
    descriptorCapacity = n;
  }
  // Sampler key: bit 0 magnification linear, bit 1 minification linear,
  // bits 4..7 U address, 8..11 V address (D3DTADDRESS: 1 wrap, 2 mirror, 3
  // clamp). Bit16 tags world draws for AF; HUD, text and the FXAA input use
  // their own level-zero sampling unchanged.
  VkSampler sampler(unsigned key) {
    // FSR gathers several frames, so it can show more texture detail than one frame of this
    // size may hold. Without it, as in photo mode, the same detail would shimmer.
    const bool for_fsr = (key & 0x10000U) && bridge_config.fsr && temporal_world_open_;
    constexpr unsigned kForFsr = 0x80000000U;
    if (for_fsr)
      key |= kForFsr;
    auto it = samplers.find(key);
    if (it != samplers.end())
      return it->second;
    auto mode = [](unsigned a) {
      return a == 2   ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
             : a == 3 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                      : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = (key & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter = (key & 2) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = mode((key >> 4) & 15);
    si.addressModeV = mode((key >> 8) & 15);
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if ((key & 0x10000U) && anisotropy() > 1) {
      si.magFilter = si.minFilter = VK_FILTER_LINEAR;
      si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
      si.anisotropyEnable = VK_TRUE;
      si.maxAnisotropy = float(anisotropy());
      si.maxLod = VK_LOD_CLAMP_NONE;
      // Half a step towards the next larger copy. Without it grass and roads at middle
      // distance looked too soft; a whole step gives little more and may shimmer.
      // The owner chose this from pictures of all three.
      si.mipLodBias = -.5f;
      // AMD's rule: log2(render size / output size) - 1.
      if (for_fsr)
        si.mipLodBias = std::log2(float(world_scale_percent()) / 100.f) - 1.f;
      ++af_samplers;
    }
    VkSampler s{};
    check_allocation(f.vkCreateSampler(device, &si, nullptr, &s), "sampler");
    try {
      samplers.emplace(key, s);
    } catch (...) {
      f.vkDestroySampler(device, s, nullptr);
      throw;
    }
    return s;
  }
  // Set while the mission loads: pipelines made then do not interrupt play.
  bool warming_scene_pipelines_{};
  VkPipeline pipeline(const PipelineKey &k, bool model = false, bool world = false,
                      bool lit = false, bool native_geometry = false, bool clockwise_front = false,
                      bool screen_2d = false, bool native_transparent = false) {
      // points uses bit56 (0/1); bit57 distinguishes this private model pipeline;
      // bit60 selects the instanced screen-2D vertex expansion pipeline.
      const std::uint64_t key =
          k.packed() | (model ? (1ULL << 57) : 0ULL) | (world ? (1ULL << 58) : 0ULL) |
          (lit ? (1ULL << 59) : 0ULL) | (screen_2d ? (1ULL << 60) : 0ULL) |
          (native_geometry ? (1ULL << 61) : 0ULL) | (clockwise_front ? (1ULL << 62) : 0ULL) |
          (native_transparent ? (1ULL << 63) : 0ULL);
      auto it = pipelines.find(key);
      if (it != pipelines.end())
          return it->second;
      mw34::timing::ScopedDuration pipeline_miss_timer(gpu_resource_timing_.pipeline_target());
      std::array<VkPipelineShaderStageCreateInfo, 2> st{};
      for (int i = 0; i < 2; ++i) {
          st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
          st[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
          if (screen_2d) {
              st[i].module = i ? softFrag : screen2dVert;
          } else if (lit) {
              if (i)
                  st[i].module = sunFrag;
              else if (world)
                  st[i].module = sunWorldVert;
              else if (model)
                  st[i].module = sunModelVert;
              else
                  st[i].module = sunTlVert;
          } else {
              if (i)
                  st[i].module = model ? frag : softFrag;
              else if (world)
                  st[i].module = worldVert;
              else if (model)
                  st[i].module = modelVert;
              else
                  st[i].module = vert;
          }
          if (!i && native_geometry)
              st[i].module = native_transparent ? nativeTransparentVert : nativeGeometryVert;
          if (!i && native_transparent && !native_geometry)
              st[i].module = lit ? sunNativeAlphaVert : nativeAlphaVert;
          st[i].pName = "main";
      }
      VkVertexInputBindingDescription vb{0, 32, VK_VERTEX_INPUT_RATE_VERTEX};
      const VkVertexInputBindingDescription screen2d_binding{
          0, sizeof(cc::geometry::Screen2DRecord), VK_VERTEX_INPUT_RATE_INSTANCE};
      const std::array<VkVertexInputAttributeDescription, 4> screen2d_attributes{
          {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
           {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
           {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
           {3, 0, VK_FORMAT_R32G32B32A32_UINT, 48}}};
      const std::array<VkVertexInputAttributeDescription, 4> va{
          {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
           {1, 0, VK_FORMAT_R32_UINT, 16},
           {2, 0, VK_FORMAT_R32_UINT, 20},
           {3, 0, VK_FORMAT_R32G32_SFLOAT, 24}}};
      const std::array<VkVertexInputBindingDescription, 2> fog_bindings{
          {vb, {2, 16, VK_VERTEX_INPUT_RATE_VERTEX}}};
      const std::array<VkVertexInputAttributeDescription, 5> fog_attributes{
          {va[0], va[1], va[2], va[3], {5, 2, VK_FORMAT_R32G32B32A32_SFLOAT, 0}}};
      VkPipelineVertexInputStateCreateInfo vi{};
      vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
      const std::array<VkVertexInputAttributeDescription, 3> ma{
          {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
           {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
           {2, 0, VK_FORMAT_R32G32_SFLOAT, 24}}};
      const std::array<VkVertexInputBindingDescription, 2> wb{
          {{0, 32, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 32, VK_VERTEX_INPUT_RATE_VERTEX}}};
      const std::array<VkVertexInputAttributeDescription, 5> wa{
          {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
           {1, 1, VK_FORMAT_R32_UINT, 16},
           {2, 1, VK_FORMAT_R32_UINT, 20},
           {3, 1, VK_FORMAT_R32G32_SFLOAT, 24},
           {4, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}}};
      const std::array<VkVertexInputBindingDescription, 3> tb{
          {{0, 32, VK_VERTEX_INPUT_RATE_VERTEX},
           {1, 12, VK_VERTEX_INPUT_RATE_VERTEX},
           {2, 16, VK_VERTEX_INPUT_RATE_VERTEX}}};
      const std::array<VkVertexInputAttributeDescription, 6> ta{
          {va[0],
           va[1],
           va[2],
           va[3],
           {4, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
           {5, 2, VK_FORMAT_R32G32B32A32_SFLOAT, 0}}};
      const bool lit_tl = lit && !model;
      // The count must follow the SAME order as the pointer below, and come from the chosen array:
      // a world draw can also be lit_tl, and its two-element array must not be read as three.
      if (native_transparent && !native_geometry) {
          vi.vertexBindingDescriptionCount = 1u;
          vi.pVertexBindingDescriptions = &vb;
          vi.vertexAttributeDescriptionCount = uint32_t(va.size());
          vi.pVertexAttributeDescriptions = va.data();
      } else if (screen_2d) {
          vi.vertexBindingDescriptionCount = 1u;
          vi.pVertexBindingDescriptions = &screen2d_binding;
          vi.vertexAttributeDescriptionCount = uint32_t(screen2d_attributes.size());
          vi.pVertexAttributeDescriptions = screen2d_attributes.data();
      } else if (world) {
          vi.vertexBindingDescriptionCount = uint32_t(wb.size());
          vi.pVertexBindingDescriptions = wb.data();
          vi.vertexAttributeDescriptionCount = lit ? 5u : 4u;
          vi.pVertexAttributeDescriptions = wa.data();
      } else if (model) {
          vi.vertexBindingDescriptionCount = 1u;
          vi.pVertexBindingDescriptions = &vb;
          vi.vertexAttributeDescriptionCount = 3u;
          vi.pVertexAttributeDescriptions = ma.data();
      } else if (lit_tl) {
          vi.vertexBindingDescriptionCount = uint32_t(tb.size());
          vi.pVertexBindingDescriptions = tb.data();
          vi.vertexAttributeDescriptionCount = uint32_t(ta.size());
          vi.pVertexAttributeDescriptions = ta.data();
      } else {
          vi.vertexBindingDescriptionCount = uint32_t(fog_bindings.size());
          vi.pVertexBindingDescriptions = fog_bindings.data();
          vi.vertexAttributeDescriptionCount = uint32_t(fog_attributes.size());
          vi.pVertexAttributeDescriptions = fog_attributes.data();
      }
      VkPipelineInputAssemblyStateCreateInfo ia{};
      ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
      ia.topology =
          k.points ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      VkPipelineViewportStateCreateInfo vps{};
      vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
      vps.viewportCount = 1;
      vps.scissorCount = 1;
      VkPipelineRasterizationStateCreateInfo rs{};
      rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
      rs.polygonMode = VK_POLYGON_MODE_FILL;
      rs.lineWidth = 1;
      // D3DCULL_CW culls clockwise screen-space triangles, D3DCULL_CCW
      // counter-clockwise ones (y down in both APIs).
      rs.cullMode = k.cull == 1 ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
      rs.frontFace = clockwise_front || k.cull == 3 ? VK_FRONT_FACE_CLOCKWISE
                                                    : VK_FRONT_FACE_COUNTER_CLOCKWISE;
      VkPipelineMultisampleStateCreateInfo ms{};
      ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
      ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      VkPipelineDepthStencilStateCreateInfo ds{};
      ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
      ds.depthTestEnable = k.zenable;
      ds.depthWriteEnable = k.zenable && k.zwrite;
      ds.depthCompareOp = VkCompareOp(k.zfunc - 1);
      auto factor = [](unsigned b) {
          static const VkBlendFactor t[] = {VK_BLEND_FACTOR_ZERO,
                                            VK_BLEND_FACTOR_ZERO,
                                            VK_BLEND_FACTOR_ONE,
                                            VK_BLEND_FACTOR_SRC_COLOR,
                                            VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                            VK_BLEND_FACTOR_SRC_ALPHA,
                                            VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                            VK_BLEND_FACTOR_DST_ALPHA,
                                            VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
                                            VK_BLEND_FACTOR_DST_COLOR,
                                            VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                                            VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
          return t[b];
      };
      VkPipelineColorBlendAttachmentState cb{};
      cb.colorWriteMask = 15;
      cb.blendEnable = k.blend;
      unsigned src = k.src, dst = k.dst;
      if (src == kReverseSubtractBlend) {
          src = dst = 2;
          cb.colorBlendOp = VK_BLEND_OP_REVERSE_SUBTRACT;
      } else if (src == 12) {
          src = 5;
          dst = 6;
      } else if (src == 13) {
          src = 6;
          dst = 5;
      } // D3DBLEND_BOTHSRCALPHA / BOTHINVSRCALPHA
      cb.srcColorBlendFactor = factor(src);
      cb.dstColorBlendFactor = factor(dst);
      // Match the stock SDL blend modes, including the saved frame alpha.
      cb.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      VkPipelineColorBlendStateCreateInfo bs{};
      bs.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
      bs.attachmentCount = 1;
      bs.pAttachments = &cb;
      const std::array<VkDynamicState, 2> dyn{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
      VkPipelineDynamicStateCreateInfo dy{};
      dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
      dy.dynamicStateCount = 2;
      dy.pDynamicStates = dyn.data();
      VkGraphicsPipelineCreateInfo pi{};
      pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
      pi.stageCount = 2;
      pi.pStages = st.data();
      pi.pVertexInputState = &vi;
      pi.pInputAssemblyState = &ia;
      pi.pViewportState = &vps;
      pi.pRasterizationState = &rs;
      pi.pMultisampleState = &ms;
      pi.pDepthStencilState = &ds;
      pi.pColorBlendState = &bs;
      pi.pDynamicState = &dy;
      pi.layout = (model || lit) ? modelLayout : pipelineLayout;
      pi.renderPass = renderPass;
      VkPipeline p{};
      check(f.vkCreateGraphicsPipelines(device, pipelineCache, 1, &pi, nullptr, &p),
            "graphics pipeline");
      if (gpu_resource_timing_.enabled && !warming_scene_pipelines_)
          std::fprintf(stderr, "[PIPELINE] not warmed key=0x%016llx\n",
                       static_cast<unsigned long long>(key));
      return pipelines[key] = p;
  }
  void barrier(VkImage img, VkImageLayout from, VkImageLayout to,
               VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags ss,
               VkPipelineStageFlags ds, VkImageAspectFlags aspect,
               unsigned base = 0, unsigned levels = 1) {
    barrier_in(cmd, img, from, to, src, dst, ss, ds, aspect, base, levels);
  }
  void barrier_in(VkCommandBuffer commands, VkImage img, VkImageLayout from, VkImageLayout to,
                  VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags ss,
                  VkPipelineStageFlags ds, VkImageAspectFlags aspect,
                  unsigned base = 0, unsigned levels = 1) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {aspect, base, levels, 0, 1};
    f.vkCmdPipelineBarrier(commands, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
  }
  // Round both edges independently, then derive the extent. Rounding an extent
  // alone can leave gaps between adjacent guest rectangles at fractional
  // scales.
  VkRect2D scaled(const VkRect2D &r) const {
    if (rw == width && rh == height)
      return r;
    const int x0 = int(std::lround(r.offset.x * double(scale_x))),
              y0 = int(std::lround(r.offset.y * (double(rh) / height)));
    const int x1 = int(std::lround((r.offset.x + int(r.extent.width)) *
                                   double(scale_x))),
              y1 = int(std::lround((r.offset.y + int(r.extent.height)) *
                                   (double(rh) / height)));
    return {{x0, y0},
            {unsigned(std::max(x1 - x0, 0)), unsigned(std::max(y1 - y0, 0))}};
  }
  void blit_img(VkImage src, unsigned sw, unsigned sh, VkImage dst, unsigned dw,
                unsigned dh, VkImageAspectFlags aspect, VkFilter filter) {
    VkImageBlit b{};
    b.srcSubresource = b.dstSubresource = {aspect, 0, 0, 1};
    b.srcOffsets[1] = {int(sw), int(sh), 1};
    b.dstOffsets[1] = {int(dw), int(dh), 1};
    f.vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, filter);
  }
  // Guest-resolution upload into the target images (which are in
  // transfer-destination layout).
  void copy_in_scaled(VkDeviceSize depthOffset) {
    if (rw == width && rh == height) {
      copyIn(upload.buffer, 0, colorImage.image, width, height,
             VK_IMAGE_ASPECT_COLOR_BIT);
      copyIn(upload.buffer, depthOffset, depthImage.image, width, height,
             VK_IMAGE_ASPECT_DEPTH_BIT);
      return;
    }
    for (auto [img, aspect] :
         {std::pair{colorLo.image,
                    VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT)},
          {depthLo.image, VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)}})
      barrier(img, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, aspect);
    copyIn(upload.buffer, 0, colorLo.image, width, height,
           VK_IMAGE_ASPECT_COLOR_BIT);
    copyIn(upload.buffer, depthOffset, depthLo.image, width, height,
           VK_IMAGE_ASPECT_DEPTH_BIT);
    for (auto [img, aspect] :
         {std::pair{colorLo.image,
                    VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT)},
          {depthLo.image, VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)}})
      barrier(img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              aspect);
    blit_img(colorLo.image, width, height, colorImage.image, rw, rh,
             VK_IMAGE_ASPECT_COLOR_BIT, VK_FILTER_NEAREST);
    blit_img(depthLo.image, width, height, depthImage.image, rw, rh,
             VK_IMAGE_ASPECT_DEPTH_BIT, VK_FILTER_NEAREST);
  }
  // Guest color plus full-raster D32 copy. Keep depth resampling out of the
  // driver's image-blit path; copy_back samples it at the guest boundary.
  void copy_out_scaled(VkDeviceSize depthOffset) {
    if (rw == width && rh == height) {
      copyOut(colorImage.image, readback.buffer, 0, VK_IMAGE_ASPECT_COLOR_BIT);
      copyOut(depthImage.image, readback.buffer, depthOffset,
              VK_IMAGE_ASPECT_DEPTH_BIT);
      return;
    }
    barrier(colorLo.image, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    blit_img(colorImage.image, rw, rh, colorLo.image, width, height,
             VK_IMAGE_ASPECT_COLOR_BIT, VK_FILTER_LINEAR);
    barrier(colorLo.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    copyOut(colorLo.image, readback.buffer, 0, VK_IMAGE_ASPECT_COLOR_BIT);
    copyOut(depthImage.image, readback.buffer, depthOffset,
            VK_IMAGE_ASPECT_DEPTH_BIT, rw, rh);
  }
  void copyIn(VkBuffer buf, VkDeviceSize off, VkImage img, unsigned w,
              unsigned h, VkImageAspectFlags aspect) {
    VkBufferImageCopy c{};
    c.bufferOffset = off;
    c.imageSubresource = {aspect, 0, 0, 1};
    c.imageExtent = {w, h, 1};
    f.vkCmdCopyBufferToImage(cmd, buf, img,
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
  }
  void copyOut(VkImage img, VkBuffer buf, VkDeviceSize off,
               VkImageAspectFlags aspect, unsigned copy_width = 0,
               unsigned copy_height = 0) {
    VkBufferImageCopy c{};
    c.bufferOffset = off;
    c.imageSubresource = {aspect, 0, 0, 1};
    c.imageExtent = {copy_width ? copy_width : width,
                     copy_height ? copy_height : height, 1};
    f.vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             buf, 1, &c);
  }

  bool surface(cc_mw3_re::platform::NativeWindowHandle hwnd) {
    if (dxgi.active()) {
      presentWindow = hwnd;
      return true;
    }
    if (surface_source.create) {
      windowSurface = surface_source.create(instance);
      presentWindow = hwnd;
      return windowSurface != VK_NULL_HANDLE;
    }
#if defined(_WIN32)
    windowSurface = cc_mw3_re::platform::create_win32_surface(
        instance, hwnd, f.vkCreateWin32SurfaceKHR);
#else
    windowSurface = VK_NULL_HANDLE;
#endif
    check(windowSurface != VK_NULL_HANDLE ? VK_SUCCESS
                                          : VK_ERROR_INITIALIZATION_FAILED,
          "window surface");
    VkBool32 ok = VK_FALSE;
    check(
        f.vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, windowSurface, &ok),
        "surface support");
    if (!ok) {
      dropSurface();
      return false;
    }
    presentWindow = hwnd;
    return true;
  }
  void dropSurface() {
    if (windowSurface) {
      if (surface_source.destroy)
        surface_source.destroy(instance, windowSurface);
      else
        f.vkDestroySurfaceKHR(instance, windowSurface, nullptr);
    }
    windowSurface = {};
    presentWindow = {};
  }
  void dropSwapchain() {
#if defined(_WIN32)
    retire_editor();
#endif
    if (dxgi.active()) {
      dxgi.reset_window();
      return;
    }
    if (!swapchain)
      return;
    ++swapchain_generation;
    swapchain_mode = VK_PRESENT_MODE_MAX_ENUM_KHR;
    (void)vk_trace_.wait_device_idle(
        trace::WaitKind::DeviceWaitIdleDropSwapchain,
        [&] { return f.vkDeviceWaitIdle(device); });
    exclusive_fullscreen_.release(device, swapchain);
    f.vkDestroySwapchainKHR(device, swapchain, nullptr);
    for (auto sem : swapRendered)
      f.vkDestroySemaphore(device, sem, nullptr);
    swapRendered.clear();
    swapchain = {};
    swapImages.clear();
    swapFormat = VK_FORMAT_UNDEFINED;
  }
  // A zero-sized surface is a temporary no-present state. A changed extent
  // drains presentation and rebuilds both the swapchain and its per-image
  // semaphores.
  bool swapchainReady() {
    if (dxgi.active()) {
      long cw = 0, ch = 0;
      if (surface_source.get_drawable_size) {
        surface_source.get_drawable_size(presentWindow, &cw, &ch);
      } else {
        cc_mw3_re::platform::get_window_client_rect(child, &cw, &ch);
      }
      if ((!surface_source.create &&
           cc_mw3_re::platform::is_window_iconic(presentParent)) ||
          cw <= 0 || ch <= 0)
        return false;
      dxgi.prepare(static_cast<HWND>(child), unsigned(cw), unsigned(ch));
      swapExtent = {unsigned(cw), unsigned(ch)};
      return true;
    }
    VkSurfaceCapabilitiesKHR caps{};
    if (const VkResult r = f.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
            gpu, windowSurface, &caps);
        r != VK_SUCCESS) {
      long rw = 0, rh = 0;
      cc_mw3_re::platform::get_window_client_rect(presentWindow, &rw, &rh);
      throw std::runtime_error(
          "Vulkan presenter: surface capabilities failed (" +
          std::to_string(int(r)) + ") for window " +
          std::to_string(reinterpret_cast<std::uintptr_t>(presentWindow)) +
          " valid " +
          std::to_string(cc_mw3_re::platform::is_window_valid(presentWindow)) +
          " visible " +
          std::to_string(
              cc_mw3_re::platform::is_window_visible(presentWindow)) +
          " client " + std::to_string(rw) + "x" + std::to_string(rh) +
          " style " +
          std::to_string(cc_mw3_re::platform::get_window_style(presentWindow)) +
          " exstyle " +
          std::to_string(
              cc_mw3_re::platform::get_window_exstyle(presentWindow)));
    }
    VkExtent2D e = caps.currentExtent;
    if (e.width == 0xffffffffu) {
      long rw = 0, rh = 0;
      if (surface_source.get_drawable_size) {
        surface_source.get_drawable_size(presentWindow, &rw, &rh);
      } else {
        cc_mw3_re::platform::get_window_client_rect(presentWindow, &rw, &rh);
      }
      e = {unsigned(rw), unsigned(rh)};
    }
    if (!e.width || !e.height)
      return false;
    if (swapchain && e.width == swapExtent.width &&
        e.height == swapExtent.height)
      return syncExclusive();
    dropSwapchain();
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
      throw std::runtime_error(
          "Vulkan presenter: swapchain images cannot be transfer destinations");
    unsigned n = 0;
    check(
        f.vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, windowSurface, &n, nullptr),
        "surface formats");
    std::vector<VkSurfaceFormatKHR> formats(n);
    check(f.vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, windowSurface, &n,
                                                 formats.data()),
          "surface formats");
    VkSurfaceFormatKHR fmt = formats.at(0);
    for (const auto &x : formats)
      if (x.format == VK_FORMAT_B8G8R8A8_UNORM)
        fmt = x;
    VkSwapchainCreateInfoKHR sc{};
    sc.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sc.surface = windowSurface;
    exclusive_fullscreen_.setup_swapchain_chain(presentParent);
    if (exclusive_fullscreen_.is_device_exclusive()) {
      if (!exclusive_fullscreen_.validate_swapchain_support(gpu, windowSurface))
        throw std::runtime_error("Exclusive fullscreen is not supported for "
                                 "this window and monitor");
      sc.pNext = exclusive_fullscreen_.swapchain_pnext();
    } else if (exclusive_fullscreen_.can_opt_out_of_driver_exclusive()) {
      sc.pNext = exclusive_fullscreen_.driver_opt_out_pnext();
    }
    sc.minImageCount = std::max(caps.minImageCount, 2u);
    if (caps.maxImageCount)
      sc.minImageCount = std::min(sc.minImageCount, caps.maxImageCount);
    sc.imageFormat = fmt.format;
    sc.imageColorSpace = fmt.colorSpace;
    sc.imageExtent = e;
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (bridge_config.strict_swapchain_readback) {
      if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        throw std::runtime_error("strict Vulkan swapchain cannot be read back");
      if (fmt.format != VK_FORMAT_B8G8R8A8_UNORM && fmt.format != VK_FORMAT_B8G8R8A8_SRGB &&
          fmt.format != VK_FORMAT_R8G8B8A8_UNORM && fmt.format != VK_FORMAT_R8G8B8A8_SRGB)
        throw std::runtime_error("strict Vulkan swapchain needs an 8-bit BGRA or RGBA format");
      sc.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc.preTransform = caps.currentTransform;
    sc.compositeAlpha =
        (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
            : VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha &
                                          -caps.supportedCompositeAlpha);
    sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    // The diagnostic hashes every pixel, including any obscured part of the window.
    sc.clipped = bridge_config.strict_swapchain_readback ? VK_FALSE : VK_TRUE;
    if (bridge_config.require_immediate_present &&
        (bridge_config.vsync || !f.vkGetPhysicalDeviceSurfacePresentModesKHR))
      throw std::runtime_error("Benchmark requires native IMMEDIATE presentation with v-sync off");
    if (!bridge_config.vsync && f.vkGetPhysicalDeviceSurfacePresentModesKHR) {
      unsigned pm = 0;
      const VkResult count_result =
          f.vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, windowSurface, &pm, nullptr);
      std::vector<VkPresentModeKHR> modes(pm);
      const VkResult list_result =
          f.vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, windowSurface, &pm, modes.data());
      if (bridge_config.require_immediate_present &&
          (count_result != VK_SUCCESS || list_result != VK_SUCCESS || modes.empty()))
        throw std::runtime_error("Benchmark could not enumerate Vulkan present modes");
      modes.resize(std::min<size_t>(pm, modes.size()));
      auto has = [&](VkPresentModeKHR m) {
        return std::find(modes.begin(), modes.end(), m) != modes.end();
      };
      sc.presentMode =
          has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR
          : has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR
                                             : VK_PRESENT_MODE_FIFO_KHR;
      if (bridge_config.require_immediate_present && sc.presentMode != VK_PRESENT_MODE_IMMEDIATE_KHR)
        throw std::runtime_error("Benchmark requires VK_PRESENT_MODE_IMMEDIATE_KHR");
      static bool told = false;
      if (!told) {
        told = true;
        MW3_LOG(I, "Vsync off: present mode %s\n",
                     sc.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR
                         ? "IMMEDIATE"
                     : sc.presentMode == VK_PRESENT_MODE_MAILBOX_KHR
                         ? "MAILBOX"
                         : "FIFO (no alternative)");
      }
    }
    check(f.vkCreateSwapchainKHR(device, &sc, nullptr, &swapchain),
          "swapchain");
    ++swapchain_generation;
    swapchain_mode = sc.presentMode;
    static bool fullscreen_policy_told = false;
    if (!fullscreen_policy_told) {
      fullscreen_policy_told = true;
      const char *policy = "left to the driver";
      if (exclusive_fullscreen_.is_device_exclusive())
        policy = "controlled by the game";
      else if (exclusive_fullscreen_.can_opt_out_of_driver_exclusive())
        policy = "refused (borderless and windowed)";
      MW3_LOG(I, "Exclusive fullscreen: %s\n", policy);
    }
    check(f.vkGetSwapchainImagesKHR(device, swapchain, &n, nullptr),
          "swapchain images");
    swapImages.resize(n);
    check(f.vkGetSwapchainImagesKHR(device, swapchain, &n, swapImages.data()),
          "swapchain images");
    swapRendered.resize(n);
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (auto &sem : swapRendered)
      check(f.vkCreateSemaphore(device, &semaphoreInfo, nullptr, &sem),
            "per-image presentation semaphore");
    swapExtent = e;
    swapFormat = fmt.format;
    return syncExclusive();
  }
  cc_mw3_re::platform::ExclusiveFullscreenHandler exclusive_fullscreen_;
  bool exclusiveRequested() const {
    return bridge_config.window_mode == "fullscreen";
  }
  bool syncExclusive() {
    return exclusive_fullscreen_.sync(device, swapchain, presentParent);
  }
  bool srcRgba{};
  void presentSource(unsigned w, unsigned h, bool rgba32 = false) {
    (void)vk_trace_.wait_device_idle(
        trace::WaitKind::DeviceWaitIdlePresentSource,
        [&] { return f.vkDeviceWaitIdle(device); });
    if (srcImage.view)
      f.vkDestroyImageView(device, srcImage.view, nullptr);
    if (srcImage.image)
      f.vkDestroyImage(device, srcImage.image, nullptr);
    if (srcImage.memory)
      release_memory(device, srcImage.memory, nullptr);
    srcImage = {};
    image(srcImage.image, srcImage.memory, srcImage.view, w, h,
          rgba32 ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16,
          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT);
    srcWidth = w;
    srcHeight = h;
    srcRgba = rgba32;
  }
  // Drain all queued work before releasing resources. Views precede images, and
  // image/buffer handles precede their backing memory; the loader is released
  // last.
  void shutdown() {
    // #521: stop being the renderer a lost device reports from, before anything
    // is torn down. Only this renderer's own registration is cleared, so an old
    // renderer's teardown never clears a newer one's.
    Renderer *self = this;
    fault_owner().compare_exchange_strong(self, nullptr);
#if defined(_WIN32)
    editor_retire_for_shutdown();
#endif
    if (!device) {
      vk_trace_.destroy_device();
      dropSurface();
      if (instance && f.vkDestroyInstance)
        f.vkDestroyInstance(instance, nullptr);
      loader.unload();
      return;
    }
    const VkResult shutdown_idle_result = vk_trace_.wait_device_idle(
        trace::WaitKind::DeviceWaitIdleShutdown,
        [&] { return f.vkDeviceWaitIdle(device); });
    (void)shutdown_idle_result;
    destroy_spare_slots();
    destroy_native_alpha_outputs();
    collect_profile_queries();
    if (profile_queries) {
      MW3_LOG(I,
                   "GPU scene profile (includes warmup/inline quality; "
                   "excludes separate "
                   "quality/presentation): "
                   "%llu submissions, %.4f ms\n",
                   (unsigned long long)profile_gpu_submissions,
                   double(profile_gpu_ticks) * profile_timestamp_period /
                       1000000.0);
      f.vkDestroyQueryPool(device, profile_queries, nullptr);
      profile_queries = VK_NULL_HANDLE;
    }
    if (profile_cpu)
      MW3_LOG(
          I, "CPU scene wait profile (includes warmup): %.4f ms\n",
          double(profile_wait_ticks) * 1000.0 / SDL_GetPerformanceFrequency());
    MW3_LOG(I,
                 "Submission: %llu logical draws, %llu GPU draws, %llu "
                 "adjacent TL draws combined\n",
                 (unsigned long long)draws, (unsigned long long)submitted_draws,
                 (unsigned long long)combined_draws);
    log_zoom_vram_stats("summary", true);
    destroy_menu_ripple_pipeline();
    destroy_lens_flare();
    destroy_canopy();
    destroy_wet_prepare();
    destroy_fsr();
    destroy_temporal();
    if (qualityPipeline)
      f.vkDestroyPipeline(device, qualityPipeline, nullptr);
    if (nightVisibilityPipeline)
      f.vkDestroyPipeline(device, nightVisibilityPipeline, nullptr);
    if (nightVisibilityFrag)
      f.vkDestroyShaderModule(device, nightVisibilityFrag, nullptr);
    if (qualityLayout)
      f.vkDestroyPipelineLayout(device, qualityLayout, nullptr);
    if (qualityPool)
      f.vkDestroyDescriptorPool(device, qualityPool, nullptr);
    if (qualityVert)
      f.vkDestroyShaderModule(device, qualityVert, nullptr);
    if (qualityFrag)
      f.vkDestroyShaderModule(device, qualityFrag, nullptr);
    for (auto &[key, b] : model_buffers)
      for (Buffer *p : {&b.local, &b.staging, &b.indices, &b.index_staging}) {
        if (p->buffer)
          f.vkDestroyBuffer(device, p->buffer, nullptr);
        if (p->memory)
          release_memory(device, p->memory, nullptr);
      }
    model_buffers.clear();
    if (emission_draw_records)
      MW3_LOG(I,
                   "Draw emission storage: %llu draw records, %llu payloads, "
                   "Draw size %zu bytes\n",
                   (unsigned long long)emission_draw_records,
                   (unsigned long long)emission_payloads, sizeof(Draw));
    destroy_tiled();
    destroy_gpu_hang();
    for (auto &[k, t] : textures)
      destroy(t);
    for (auto &[key, cached] : height_images)
      destroy(cached.texture);
    height_images.clear();
    destroy(white);
    destroy(flatNormal);
    for (auto &[k, p] : pipelines)
      f.vkDestroyPipeline(device, p, nullptr);
    if (pipelineCache) {
      f.vkDestroyPipelineCache(device, pipelineCache, nullptr);
      pipelineCache = VK_NULL_HANDLE;
    }
    for (auto &[k, s] : samplers)
      f.vkDestroySampler(device, s, nullptr);
    dxgi.detach();
    dropSwapchain();
    dropSurface();
    if (child)
      cc_mw3_re::platform::destroy_present_child(child);
    if (srcImage.view)
      f.vkDestroyImageView(device, srcImage.view, nullptr);
    if (srcImage.image)
      f.vkDestroyImage(device, srcImage.image, nullptr);
    if (srcImage.memory)
      release_memory(device, srcImage.memory, nullptr);
    if (acquired)
      f.vkDestroySemaphore(device, acquired, nullptr);
    if (presentFence)
      f.vkDestroyFence(device, presentFence, nullptr);
    if (presentPool)
      f.vkDestroyCommandPool(device, presentPool, nullptr);
    for (Buffer *b : {&upload, &readback, &vertexBuffer, &screen2dBuffer,
                      &normalBuffer, &fogBuffer, &texUpload, &presentUpload, &performanceUpload,
                      &sunBuffer, &skinBuffer, &effectBuffer, &height_upload})
      if (b->buffer) {
        f.vkDestroyBuffer(device, b->buffer, nullptr);
        release_memory(device, b->memory, nullptr);
      }
    if (worldColor.image || reduced_world_frames || reduced_world_scenes ||
        world_promotions) {
      MW3_LOG(I,
                   "World resolution: reduced frames %llu, reduced scenes %llu, "
                   "promotions %llu, world-phase promotions %llu, other promotions %llu\n",
                   (unsigned long long)reduced_world_frames,
                   (unsigned long long)reduced_world_scenes,
                   (unsigned long long)world_promotions,
                   (unsigned long long)world_phase_promotions,
                   (unsigned long long)other_promotions);
    }
    if (speculative_mission_targets_) {
      destroy_target_set(*speculative_mission_targets_);
      speculative_mission_targets_.reset();
    }
    if (retained_mission_targets_) {
      destroy_target_set(*retained_mission_targets_);
      retained_mission_targets_.reset();
    }
    active_mission_targets_ = false;
    active_mission_config_ = {};
    mission_heap_budget_active_ = false;
    pending_heap_reservations_.clear();
    destroy_world_target();
    if (framebuffer)
      f.vkDestroyFramebuffer(device, framebuffer, nullptr);
    framebuffer = VK_NULL_HANDLE;
    for (Image *i :
         {&colorImage, &depthImage, &softDepthImage, &sceneColorImage, &effectsColorImage, &colorLo, &depthLo, &qualitySource,
          &menuRippleSource}) {
        if (i->view)
            f.vkDestroyImageView(device, i->view, nullptr);
        if (i->image)
            f.vkDestroyImage(device, i->image, nullptr);
        if (i->memory)
            release_memory(device, i->memory, nullptr);
        *i = {};
    }
    menu_ripple_rw = menu_ripple_rh = 0;
    f.vkDestroyRenderPass(device, renderPass, nullptr);
    f.vkDestroyDescriptorPool(device, descriptorPool, nullptr);
    if (modelLayout)
      f.vkDestroyPipelineLayout(device, modelLayout, nullptr);
    f.vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
    if (softDepthPool)
      f.vkDestroyDescriptorPool(device, softDepthPool, nullptr);
    if (softDepthSetLayout)
      f.vkDestroyDescriptorSetLayout(device, softDepthSetLayout, nullptr);
    f.vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
    drop_fixture_shadow();
    if (shadowPipeline)
      f.vkDestroyPipeline(device, shadowPipeline, nullptr);
    if (shadowLayout)
      f.vkDestroyPipelineLayout(device, shadowLayout, nullptr);
    if (shadowFramebuffer)
      f.vkDestroyFramebuffer(device, shadowFramebuffer, nullptr);
    if (shadowPass)
      f.vkDestroyRenderPass(device, shadowPass, nullptr);
    if (shadowSampler)
      f.vkDestroySampler(device, shadowSampler, nullptr);
    if (shadowView)
      f.vkDestroyImageView(device, shadowView, nullptr);
    if (shadowImage)
      f.vkDestroyImage(device, shadowImage, nullptr);
    if (shadowMemory)
      release_memory(device, shadowMemory, nullptr);
    if (shadowVert)
      f.vkDestroyShaderModule(device, shadowVert, nullptr);
    if (sunSetLayout)
      f.vkDestroyDescriptorSetLayout(device, sunSetLayout, nullptr);
    if (normalSetLayout)
      f.vkDestroyDescriptorSetLayout(device, normalSetLayout, nullptr);
    if (sunWorldVert)
      f.vkDestroyShaderModule(device, sunWorldVert, nullptr);
    if (nativeGeometryVert)
      f.vkDestroyShaderModule(device, nativeGeometryVert, nullptr);
    if (nativeTransparentVert)
        f.vkDestroyShaderModule(device, nativeTransparentVert, nullptr);
    if (nativeAlphaVert)
        f.vkDestroyShaderModule(device, nativeAlphaVert, nullptr);
    if (sunNativeAlphaVert)
        f.vkDestroyShaderModule(device, sunNativeAlphaVert, nullptr);
    if (sunModelVert)
      f.vkDestroyShaderModule(device, sunModelVert, nullptr);
    if (sunTlVert)
      f.vkDestroyShaderModule(device, sunTlVert, nullptr);
    if (sunFrag)
      f.vkDestroyShaderModule(device, sunFrag, nullptr);
    if (modelVert)
      f.vkDestroyShaderModule(device, modelVert, nullptr);
    if (worldVert)
      f.vkDestroyShaderModule(device, worldVert, nullptr);
    if (screen2dVert)
      f.vkDestroyShaderModule(device, screen2dVert, nullptr);
    f.vkDestroyShaderModule(device, vert, nullptr);
    f.vkDestroyShaderModule(device, frag, nullptr);
    f.vkDestroyShaderModule(device, softFrag, nullptr);
    f.vkDestroyFence(device, fence, nullptr);
    f.vkDestroyCommandPool(device, commandPool, nullptr);
    vk_trace_.destroy_device();
    f.vkDestroyDevice(device, nullptr);
    f.vkDestroyInstance(instance, nullptr);
    loader.unload();
    device = {};
  }
#include "scene_slots.inc"
#include "menu_ripple_stage.inc"
#include "quality_stage.inc"
#include "range_backdrop.inc"
#include "lens_flare_stage.inc"
#include "canopy_drops_stage.inc"
#include "wet_ground_stage.inc"
#include "texture_formats.inc"
#include "world_resolution_stage.inc"
#include "temporal_stage.inc"
#include "fsr_stage.inc"
  // Move-only bundle of per-target Vulkan resources and layout/content flags
  // staged and swapped atomically under device idle.
  struct TargetSet {
    unsigned width{}, height{};
    unsigned rw{}, rh{};
    unsigned alternate_width{}, alternate_height{};
    float scale{1.f}, scale_x{1.f};
    bool target_frontend{};
    bool reduced_world_active{};
    bool discarded_reduced_world{};
    bool frame_has_reduced_world{};
    bool in_attachment_layout{};
    bool output_images_undefined{true};
    bool quality_world_dirty{};
    VkImageLayout softDepthLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout sceneColorLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkImageLayout effectsColorLayout{VK_IMAGE_LAYOUT_UNDEFINED};
    unsigned range_backdrop_set{};
    unsigned flare_sky_target{};
    std::uint64_t flare_sky_generation{};
    unsigned zoom_main_depth_target{}, zoom_pass_depth_target{};
    bool flare_zoom_started{};
    bool flare_zoom_ready{};
    std::array<float, 4> flare_zoom_bounds{};
    unsigned menu_ripple_rw{}, menu_ripple_rh{};
    bool mission_prepared{};
    MissionTargetConfig mission_config{};

    Image colorImage{}, depthImage{}, softDepthImage{}, sceneColorImage{}, effectsColorImage{};
    Image colorLo{}, depthLo{}, qualitySource{}, menuRippleSource{};
    VkFramebuffer framebuffer{};
    Image worldColor{}, worldDepth{};
    VkFramebuffer worldFramebuffer{};
    std::array<RangeBackdropSet, 2> range_backdrop_sets{};
    std::array<FlareSkyTarget, 2> flare_sky_targets{};
    std::array<ZoomDepthSnapshot, 2> zoom_main_depths{}, zoom_pass_depths{};

    TargetSet() = default;
    TargetSet(const TargetSet &) = delete;
    TargetSet &operator=(const TargetSet &) = delete;
    TargetSet(TargetSet &&other) noexcept { *this = std::move(other); }
    TargetSet &operator=(TargetSet &&other) noexcept {
      if (this == &other)
        return *this;
      width = std::exchange(other.width, 0u);
      height = std::exchange(other.height, 0u);
      rw = std::exchange(other.rw, 0u);
      rh = std::exchange(other.rh, 0u);
      alternate_width = std::exchange(other.alternate_width, 0u);
      alternate_height = std::exchange(other.alternate_height, 0u);
      scale = std::exchange(other.scale, 1.f);
      scale_x = std::exchange(other.scale_x, 1.f);
      target_frontend = std::exchange(other.target_frontend, false);
      reduced_world_active = std::exchange(other.reduced_world_active, false);
      discarded_reduced_world = std::exchange(other.discarded_reduced_world, false);
      frame_has_reduced_world = std::exchange(other.frame_has_reduced_world, false);
      in_attachment_layout = std::exchange(other.in_attachment_layout, false);
      output_images_undefined = std::exchange(other.output_images_undefined, true);
      quality_world_dirty = std::exchange(other.quality_world_dirty, false);
      softDepthLayout = std::exchange(other.softDepthLayout, VK_IMAGE_LAYOUT_UNDEFINED);
      sceneColorLayout = std::exchange(other.sceneColorLayout, VK_IMAGE_LAYOUT_UNDEFINED);
      effectsColorLayout = std::exchange(other.effectsColorLayout, VK_IMAGE_LAYOUT_UNDEFINED);
      range_backdrop_set = std::exchange(other.range_backdrop_set, 0u);
      flare_sky_target = std::exchange(other.flare_sky_target, 0u);
      flare_sky_generation = std::exchange(other.flare_sky_generation, 0u);
      zoom_main_depth_target = std::exchange(other.zoom_main_depth_target, 0u);
      zoom_pass_depth_target = std::exchange(other.zoom_pass_depth_target, 0u);
      flare_zoom_started = std::exchange(other.flare_zoom_started, false);
      flare_zoom_ready = std::exchange(other.flare_zoom_ready, false);
      flare_zoom_bounds = std::exchange(other.flare_zoom_bounds, {});
      menu_ripple_rw = std::exchange(other.menu_ripple_rw, 0u);
      menu_ripple_rh = std::exchange(other.menu_ripple_rh, 0u);
      mission_prepared = std::exchange(other.mission_prepared, false);
      mission_config = std::exchange(other.mission_config, {});
      colorImage = std::exchange(other.colorImage, {});
      depthImage = std::exchange(other.depthImage, {});
      softDepthImage = std::exchange(other.softDepthImage, {});
      sceneColorImage = std::exchange(other.sceneColorImage, {});
      effectsColorImage = std::exchange(other.effectsColorImage, {});
      colorLo = std::exchange(other.colorLo, {});
      depthLo = std::exchange(other.depthLo, {});
      qualitySource = std::exchange(other.qualitySource, {});
      menuRippleSource = std::exchange(other.menuRippleSource, {});
      framebuffer = std::exchange(other.framebuffer, VK_NULL_HANDLE);
      worldColor = std::exchange(other.worldColor, {});
      worldDepth = std::exchange(other.worldDepth, {});
      worldFramebuffer = std::exchange(other.worldFramebuffer, VK_NULL_HANDLE);
      range_backdrop_sets = std::exchange(other.range_backdrop_sets, {});
      flare_sky_targets = std::exchange(other.flare_sky_targets, {});
      zoom_main_depths = std::exchange(other.zoom_main_depths, {});
      zoom_pass_depths = std::exchange(other.zoom_pass_depths, {});
      return *this;
    }
  };
  struct ScopedTargetSet {
    Renderer &owner;
    TargetSet set{};
    ~ScopedTargetSet() { owner.destroy_target_set(set); }
  };
  std::optional<TargetSet> retained_mission_targets_{};
  std::optional<TargetSet> speculative_mission_targets_{};
  bool active_mission_targets_{};
  MissionTargetConfig active_mission_config_{};
  std::uint64_t target_generation_{};

  void destroy_target_set(TargetSet &set) noexcept {
    if (!device) {
      set = TargetSet{};
      return;
    }
    for (auto &backdrop_set : set.range_backdrop_sets)
      destroy_range_backdrop_set(backdrop_set);
    for (auto &sky_target : set.flare_sky_targets) {
      destroy_backdrop(sky_target.backdrop);
      destroy_range_image(sky_target.depth);
      sky_target.width = sky_target.height = 0;
    }
    for (auto &snapshot : set.zoom_main_depths) {
      destroy_range_image(snapshot.depth);
      snapshot.extent = {};
    }
    for (auto &snapshot : set.zoom_pass_depths) {
      destroy_range_image(snapshot.depth);
      snapshot.extent = {};
    }
    if (set.worldFramebuffer)
      f.vkDestroyFramebuffer(device, set.worldFramebuffer, nullptr);
    if (set.framebuffer)
      f.vkDestroyFramebuffer(device, set.framebuffer, nullptr);
    for (Image *i : {&set.worldColor, &set.worldDepth,
                     &set.colorImage, &set.depthImage, &set.softDepthImage,
                     &set.sceneColorImage, &set.effectsColorImage, &set.colorLo,
                     &set.depthLo, &set.qualitySource, &set.menuRippleSource})
      destroy_range_image(*i);
    set = TargetSet{};
  }
  void swap_target_set(TargetSet &set) noexcept {
    std::swap(width, set.width);
    std::swap(height, set.height);
    std::swap(rw, set.rw);
    std::swap(rh, set.rh);
    std::swap(alternate_width, set.alternate_width);
    std::swap(alternate_height, set.alternate_height);
    std::swap(scale, set.scale);
    std::swap(scale_x, set.scale_x);
    std::swap(target_frontend, set.target_frontend);
    std::swap(reduced_world_active, set.reduced_world_active);
    std::swap(discarded_reduced_world, set.discarded_reduced_world);
    std::swap(frame_has_reduced_world, set.frame_has_reduced_world);
    std::swap(in_attachment_layout, set.in_attachment_layout);
    std::swap(output_images_undefined, set.output_images_undefined);
    std::swap(quality_world_dirty, set.quality_world_dirty);
    std::swap(softDepthLayout, set.softDepthLayout);
    std::swap(sceneColorLayout, set.sceneColorLayout);
    std::swap(effectsColorLayout, set.effectsColorLayout);
    std::swap(range_backdrop_set, set.range_backdrop_set);
    std::swap(flare_sky_target_, set.flare_sky_target);
    std::swap(flare_sky_generation_, set.flare_sky_generation);
    std::swap(zoom_main_depth_target_, set.zoom_main_depth_target);
    std::swap(zoom_pass_depth_target_, set.zoom_pass_depth_target);
    std::swap(flare_zoom_started_, set.flare_zoom_started);
    std::swap(flare_zoom_ready_, set.flare_zoom_ready);
    std::swap(flare_zoom_bounds_, set.flare_zoom_bounds);
    std::swap(menu_ripple_rw, set.menu_ripple_rw);
    std::swap(menu_ripple_rh, set.menu_ripple_rh);
    std::swap(active_mission_targets_, set.mission_prepared);
    std::swap(active_mission_config_, set.mission_config);
    std::swap(colorImage, set.colorImage);
    std::swap(depthImage, set.depthImage);
    std::swap(softDepthImage, set.softDepthImage);
    std::swap(sceneColorImage, set.sceneColorImage);
    std::swap(effectsColorImage, set.effectsColorImage);
    std::swap(colorLo, set.colorLo);
    std::swap(depthLo, set.depthLo);
    std::swap(qualitySource, set.qualitySource);
    std::swap(menuRippleSource, set.menuRippleSource);
    std::swap(framebuffer, set.framebuffer);
    std::swap(worldColor, set.worldColor);
    std::swap(worldDepth, set.worldDepth);
    std::swap(worldFramebuffer, set.worldFramebuffer);
    std::swap(range_backdrop_sets, set.range_backdrop_sets);
    std::swap(flare_sky_targets_, set.flare_sky_targets);
    std::swap(zoom_main_depths_, set.zoom_main_depths);
    std::swap(zoom_pass_depths_, set.zoom_pass_depths);
    if (bridge_config.temporal_inputs) {
      destroy_temporal_targets();
      reset_temporal_jitter();
    }
  }
  void warm_target_descriptors() {
    (void)sampler((3U << 4) | (3U << 8));
    (void)sampler(3U | (3U << 4) | (3U << 8));
  }
  void commit_target_descriptors() noexcept {
    update_soft_edge_set();
    if (world_filter_enabled() && qualitySet && qualitySource.view) {
      const auto linear_it = samplers.find(3U | (3U << 4) | (3U << 8));
      if (linear_it == samplers.end())
        return;
      VkDescriptorImageInfo info{linear_it->second,
                                 qualitySource.view,
                                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      VkWriteDescriptorSet wr{};
      wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      wr.dstSet = qualitySet;
      wr.descriptorCount = 1;
      wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      wr.pImageInfo = &info;
      f.vkUpdateDescriptorSets(device, 1, &wr, 0, nullptr);
    }
  }
  bool config_changed_for_target() const {
    const auto expected = mission_target_config(false);
    return active_mission_config_.world_scale_percent != expected.world_scale_percent ||
           active_mission_config_.remaster_width != expected.remaster_width ||
           active_mission_config_.remaster_height != expected.remaster_height ||
           active_mission_config_.samples_x != expected.samples_x ||
           active_mission_config_.samples_y != expected.samples_y ||
           active_mission_config_.fxaa != expected.fxaa ||
           active_mission_config_.lens_flare != expected.lens_flare;
  }
  bool needs_target_update(unsigned w, unsigned h, bool frontend,
                           bool require_mission = false) const {
    if (!colorImage.image || w != width || h != height || scale_req != scale ||
        frontend != target_frontend)
      return true;
    if (!frontend && (require_mission || retained_mission_targets_.has_value() ||
                      speculative_mission_targets_.has_value()) &&
        !active_mission_targets_)
      return true;
    if (!frontend &&
        ((retained_mission_targets_ && mission_target_matches(*retained_mission_targets_, w, h)) ||
         (speculative_mission_targets_ &&
          mission_target_matches(*speculative_mission_targets_, w, h))))
      return true;
    return config_changed_for_target();
  }
  bool mission_config_matches_exact(const TargetSet &set, unsigned w, unsigned h,
                                    const MissionTargetConfig &config) const {
    return set.mission_prepared && !set.target_frontend && set.width == w && set.height == h &&
           set.mission_config == config;
  }
  bool mission_config_matches_for_swap(const TargetSet &set, unsigned w, unsigned h,
                                       const MissionTargetConfig &expected) const {
    if (!set.mission_prepared || set.target_frontend || set.width != w || set.height != h)
      return false;
    const auto &actual = set.mission_config;
    return actual.world_scale_percent == expected.world_scale_percent &&
           actual.remaster_width == expected.remaster_width &&
           actual.remaster_height == expected.remaster_height &&
           actual.samples_x == expected.samples_x &&
           actual.samples_y == expected.samples_y &&
           actual.scale == expected.scale &&
           actual.fxaa == expected.fxaa &&
           actual.lens_flare == expected.lens_flare &&
           (!expected.flare_sky || actual.flare_sky) &&
           (!flare_sky_requested_ || actual.flare_sky);
  }
  bool mission_target_matches(const TargetSet &set, unsigned w, unsigned h) const {
    return mission_config_matches_for_swap(set, w, h, mission_target_config(false));
  }
  void stage_target_set(TargetSet &dst, unsigned w, unsigned h, bool frontend,
                        bool prepare_mission, const MissionTargetConfig &config) {
    if ((config.remaster_width || config.remaster_height) &&
        (config.remaster_width < 640 || config.remaster_height < 480 ||
         config.remaster_width > 7680 || config.remaster_height > 4320))
      throw std::runtime_error(
          "Remaster output resolution outside 640x480..7680x4320");
    if (config.world_scale_percent < 50 || config.world_scale_percent > 100)
      throw std::runtime_error(
          "--cc-world-scale requires an integer from 50 to 100");
    if ((config.samples_x != 1 && config.samples_x != 2) ||
        (config.samples_y != 1 && config.samples_y != 2) ||
        (config.samples_x == 1 && config.samples_y != 1) ||
        (config.fxaa && (config.samples_x != 1 || config.samples_y != 1)))
      throw std::runtime_error("Invalid Vulkan quality configuration");
    float next_scale = config.scale;
    const bool config_widescreen =
        config.remaster_width &&
        std::uint64_t(config.remaster_width) * 3 >
            std::uint64_t(config.remaster_height) * 4;
    if (next_scale != 1.f || config_widescreen) {
      VkFormatProperties cp{}, dp{};
      f.vkGetPhysicalDeviceFormatProperties(
          gpu, rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16,
          &cp);
      f.vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_D32_SFLOAT, &dp);
      const VkFormatFeatureFlags need =
          VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
      if ((cp.optimalTilingFeatures & need) != need ||
          (dp.optimalTilingFeatures & need) != need) {
        if (config.remaster_width)
          throw std::runtime_error("GPU cannot provide the requested "
                                   "native-resolution color/depth blits");
        next_scale = 1.f;
      }
    }
    unsigned next_rw = unsigned(std::lround(double(w) * next_scale));
    unsigned next_rh = unsigned(std::lround(double(h) * next_scale));
    if (config.remaster_width) {
      if (frontend) {
        const auto fit = mw34::frontend::CanvasFit::fit(w, h, config.remaster_width,
                                                        config.remaster_height);
        next_rw = unsigned(fit.width);
        next_rh = unsigned(fit.height);
      } else {
        next_rw = config.remaster_width;
        next_rh = config.remaster_height;
      }
    }
    next_rw *= config.samples_x;
    next_rh *= config.samples_y;
    VkPhysicalDeviceProperties limits{};
    f.vkGetPhysicalDeviceProperties(gpu, &limits);
    if (next_rw > limits.limits.maxImageDimension2D ||
        next_rh > limits.limits.maxImageDimension2D ||
        next_rw > limits.limits.maxFramebufferWidth ||
        next_rh > limits.limits.maxFramebufferHeight)
      throw std::runtime_error(
          "Requested resolution and SSAA exceed GPU target limits");
    MW3_LOG(
        I,
        "Display target: output %ux%u, raster %ux%u, SSAA %ux%u, frontend %u\n",
        config.remaster_width, config.remaster_height, next_rw, next_rh,
        config.samples_x, config.samples_y, unsigned(frontend));
    dst.width = w;
    dst.height = h;
    dst.rw = next_rw;
    dst.rh = next_rh;
    dst.scale = next_scale;
    dst.scale_x = float(next_rw) / float(w);
    dst.target_frontend = frontend;
    dst.output_images_undefined = true;
    dst.in_attachment_layout = false;
    dst.quality_world_dirty = false;
    dst.softDepthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    dst.sceneColorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    dst.effectsColorLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    dst.mission_prepared = prepare_mission;
    dst.mission_config = config;
    const auto color_format =
        rgba ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16;
    const VkImageUsageFlags extra_depth_usage =
        config.lens_flare ? VK_IMAGE_USAGE_SAMPLED_BIT : 0;
    if (next_rw != w || next_rh != h || config.world_scale_percent != 100) {
      image(dst.colorLo.image, dst.colorLo.memory, dst.colorLo.view, w, h,
            color_format,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
      image(dst.depthLo.image, dst.depthLo.memory, dst.depthLo.view, w, h,
            VK_FORMAT_D32_SFLOAT,
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, TargetFaultKind::resize);
    }
    image(dst.colorImage.image, dst.colorImage.memory, dst.colorImage.view,
          next_rw, next_rh, color_format,
          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
    image(dst.depthImage.image, dst.depthImage.memory, dst.depthImage.view,
          next_rw, next_rh, VK_FORMAT_D32_SFLOAT,
          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
              extra_depth_usage,
          VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, TargetFaultKind::resize);
    image(dst.softDepthImage.image, dst.softDepthImage.memory,
          dst.softDepthImage.view, next_rw, next_rh, VK_FORMAT_D32_SFLOAT,
          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_DEPTH_BIT, 1, nullptr, TargetFaultKind::resize);
    image(dst.sceneColorImage.image, dst.sceneColorImage.memory,
          dst.sceneColorImage.view, next_rw, next_rh, color_format,
          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
              VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
    image(dst.effectsColorImage.image, dst.effectsColorImage.memory,
          dst.effectsColorImage.view, next_rw, next_rh, color_format,
          VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
          VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
    const std::array<VkImageView, 2> views{dst.colorImage.view, dst.depthImage.view};
    VkFramebufferCreateInfo fi{};
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = renderPass;
    fi.attachmentCount = 2;
    fi.pAttachments = views.data();
    fi.width = next_rw;
    fi.height = next_rh;
    fi.layers = 1;
    create_target_framebuffer(fi, dst.framebuffer, "framebuffer");
    if (config.fxaa || night_visibility_enabled()) {
      image(dst.qualitySource.image, dst.qualitySource.memory,
            dst.qualitySource.view, next_rw, next_rh, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT, 1, nullptr, TargetFaultKind::resize);
    }
    create_world_target_into(dst.worldColor, dst.worldDepth, dst.worldFramebuffer,
                             dst.alternate_width, dst.alternate_height,
                             next_rw, next_rh, w, h, frontend,
                             config.world_scale_percent, config.samples_x,
                             config.samples_y, extra_depth_usage);
    try {
      warm_target_descriptors();
    } catch (const PreloadAllocationFailure &failure) {
      last_target_failure_ = make_target_failure_snapshot(
          TargetFaultKind::resize, "sampler", next_rw, next_rh,
          false, 0, false, 0);
      last_target_failure_.vk_result = failure.result;
      throw;
    }
    if (!prepare_mission)
      return;
    const auto allocate_extent_views = [&](unsigned index, unsigned ext_w, unsigned ext_h) {
      if (rgba) {
        auto &set = dst.range_backdrop_sets[index];
        set.width = ext_w;
        set.height = ext_h;
        ensure_backdrop_at(set.backdrops[0], &set.depth, ext_w, ext_h, 0,
                           TargetFaultKind::backdrop);
        ensure_backdrop_at(set.backdrops[1], &set.depth, ext_w, ext_h, 0,
                           TargetFaultKind::backdrop);
      }
      if (config.lens_flare && config.flare_sky) {
        constexpr VkImageUsageFlags sky_depth_usage =
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        auto &sky_target = dst.flare_sky_targets[index];
        ensure_backdrop_at(sky_target.backdrop, &sky_target.depth, ext_w, ext_h,
                           sky_depth_usage, TargetFaultKind::backdrop);
        sky_target.width = ext_w;
        sky_target.height = ext_h;
      }
      if (config.lens_flare) {
        ensure_zoom_depth_snapshot(dst.zoom_main_depths[index], ext_w, ext_h,
                                   TargetFaultKind::zoom_main_depth);
        ensure_zoom_depth_snapshot(dst.zoom_pass_depths[index], ext_w, ext_h,
                                   TargetFaultKind::zoom_pass_depth);
      }
    };
    allocate_extent_views(0, next_rw, next_rh);
    if (dst.worldColor.image)
      allocate_extent_views(1, dst.alternate_width, dst.alternate_height);
  }
  bool warm_target_descriptors_with_retry(const char *type, unsigned w, unsigned h,
                                          bool return_on_oom) {
    TargetFailureRecord retry_failure{};
    bool retried = false;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
      last_target_failure_ = {};
      try {
        warm_target_descriptors();
        if (retried) {
          log_target_transaction_outcome(type, w, h, attempt + 1,
                                         TargetTransactionOutcome::succeeded_after_retry,
                                         retry_failure);
        }
        return true;
      } catch (const PreloadAllocationFailure &failure) {
        ++target_failure_count_;
        if (!last_target_failure_.valid) {
          last_target_failure_ = make_target_failure_snapshot(
              TargetFaultKind::resize, "sampler", w, h, false, 0, false, 0);
          last_target_failure_.vk_result = failure.result;
        }
        if (!first_target_failure_.valid && last_target_failure_.valid)
          first_target_failure_ = last_target_failure_;
        if (failure.result != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
          log_target_transaction_outcome(type, w, h, attempt + 1,
                                         TargetTransactionOutcome::error,
                                         last_target_failure_);
          throw;
        }
        if (attempt == 0) {
          retried = true;
          retry_failure = last_target_failure_;
          note_allocation_failure(type, 0);
          free_unused_resources();
          continue;
        }
        const auto outcome = return_on_oom ? TargetTransactionOutcome::out_of_device_memory
                                           : TargetTransactionOutcome::failed;
        log_target_transaction_outcome(type, w, h, attempt + 1, outcome,
                                       last_target_failure_);
        if (return_on_oom)
          return false;
        throw;
      }
    }
    return false;
  }
  bool stage_target_set_with_retry(ScopedTargetSet &out, unsigned w, unsigned h,
                                   bool frontend, bool prepare_mission,
                                   const MissionTargetConfig &config,
                                   bool return_on_oom) {
    const char *type = prepare_mission ? "mission targets" : "display target";
    TargetFailureRecord retry_failure{};
    bool retried = false;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
      last_target_failure_ = {};
      try {
        stage_target_set(out.set, w, h, frontend, prepare_mission, config);
        if (retried) {
          log_target_transaction_outcome(type, w, h, attempt + 1,
                                         TargetTransactionOutcome::succeeded_after_retry,
                                         retry_failure);
        }
        return true;
      } catch (const PreloadAllocationFailure &failure) {
        destroy_target_set(out.set);
        ++target_failure_count_;
        if (!last_target_failure_.valid) {
          last_target_failure_ = make_target_failure_snapshot(
              TargetFaultKind::resize, "target staging", w, h, false, 0, false, 0);
          last_target_failure_.vk_result = failure.result;
        }
        if (!first_target_failure_.valid && last_target_failure_.valid)
          first_target_failure_ = last_target_failure_;
        if (failure.result != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
          log_target_transaction_outcome(type, w, h, attempt + 1,
                                         TargetTransactionOutcome::error,
                                         last_target_failure_);
          throw;
        }
        if (attempt == 0) {
          retried = true;
          retry_failure = last_target_failure_;
          note_allocation_failure(type, last_target_failure_.size_known
                                            ? last_target_failure_.required_bytes
                                            : 0);
          free_unused_resources();
          continue;
        }
        const auto outcome = return_on_oom ? TargetTransactionOutcome::out_of_device_memory
                                           : TargetTransactionOutcome::failed;
        log_target_transaction_outcome(type, w, h, attempt + 1, outcome,
                                       last_target_failure_);
        if (return_on_oom)
          return false;
        throw;
      } catch (...) {
        destroy_target_set(out.set);
        throw;
      }
    }
    return false;
  }
};
} // namespace mw34::vkscene
