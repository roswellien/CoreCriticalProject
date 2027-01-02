#pragma once
#include <SDL3/SDL.h>

#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "frontend/core_critical/thor_socket.hpp"
#include "frontend/sdl/game_health.h"
#include "frontend/sdl/sdl_fit.h"
#include "platform/render3d.h"
#include "frontend/sdl/screenshot.h"  // Ours (#781): owned PNG request/results

// platform::Render3D on SDL3's GPU API (docs/render.md section 4): the
// original's D3DTLVERTEX draws collected over a scene, fans and strips turned
// into triangle lists, then drawn in order in one render pass with reversed
// depth (cleared to 0, GREATER_OR_EQUAL). The game's viewport rect is stretched
// over the whole back buffer, which is the window, or with any_resolution the
// frame's shape inside it (sdl_fit.h, black bars round it). Shaders are MSL for now (Metal);
// SPIR-V and DXIL come with the Windows build.
namespace platform::prepared {
struct EnvironmentSelection;
struct PackModelSource;
}

namespace sdlfe {
struct MenuRipplePass {
    float center_x{}, center_y{};
    float scale_x{1.f}, scale_y{1.f};
    float inner{}, outer{}, amplitude{}, wavelength{}, phase{};
    bool has_clip{};
    float clip_left{}, clip_top{}, clip_right{}, clip_bottom{};
};

class EditorUiSource;
namespace benchmark {
class Run;
}

enum class RendererBackend { sdl, core_critical_dxgi, core_critical_wsi };

struct CoreCriticalQuality {
  std::string antialiasing = "off";
  std::string anisotropy = "1";
  unsigned draw_distance = 800;
  unsigned fog_distance = 0;
};

struct PreparedModelBinding {
  std::string chassis, lod, mesh, textures;
  // Ours (#682): origin belongs to this binding, never inferred from its paths.
  std::shared_ptr<const platform::prepared::PackModelSource> pack_source;
};
// Ours (#971): a pack's HD cockpit for one roster model (contract 4, Cockpits).
// Normals and materials belong to the cockpit, never to the per-LOD model lists.
struct PreparedCockpitBinding {
  std::string model, mesh, textures, marks;
  std::optional<std::string> normals, materials;
  std::shared_ptr<const platform::prepared::PackModelSource> pack_source;
};
struct PreparedNormalBinding {
  std::string chassis, lod, path;
};
struct PreparedMaterialBinding {
  std::string chassis, lod, path;
};
struct PreparedSkinBinding {
  std::string chassis, lod, path;
  int32_t index{};
};
enum class DisplayMode { automatic, hdr, sdr };

// The renderer uses the window's HDR state for lighting compensation. Capture
// runs can override that decision without changing the presentation format.
inline bool lighting_uses_hdr(SDL_Window* window, DisplayMode mode) {
  if (mode != DisplayMode::automatic) return mode == DisplayMode::hdr;
  return SDL_GetBooleanProperty(SDL_GetWindowProperties(window),
                                SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
}

struct CoreCriticalAssets {
  std::vector<std::string> environment_packs;
  bool environment_packs_explicit = false;
  std::shared_ptr<const platform::prepared::EnvironmentSelection> environment;
  bool render_thread = false;
  benchmark::Run* benchmark_run = nullptr;
  bool lens_flare_explicit = false, lens_flare = false;
  // #771: mech normal map level (off, light, normal, strong or ultra). Light is
  // the default for both the launcher and direct runs; ultra is the full
  // approved 12x-equivalent bake.
  std::string mech_normals = "light";
  bool pom = false;
  unsigned pom_quality = 0; // 0 = off, 1 = low, 2 = high
  std::string geometry = "legacy";
  bool geometry_debug_normals = false;
  // Ours (#1003, #1011, prototype): refined terrain sidecars (terrain_detail.py),
  // one per operation world, drawn in place of the matching stock terrain
  // models; the simulation keeps theirs.
  std::vector<std::string> terrain_detail;
  std::string textures;
  std::vector<PreparedModelBinding> models;
  std::vector<PreparedNormalBinding> normals;
  std::vector<PreparedMaterialBinding> materials;
  std::vector<PreparedSkinBinding> skins;
  std::vector<PreparedCockpitBinding> cockpits;
  std::string skin_catalog;
  bool sun_explicit = false;
  DisplayMode display_mode = DisplayMode::automatic;
  // Development builds only (--cc-world-scale): percent of each output dimension
  // the world is shaded at; 100 keeps the original path.
  unsigned world_scale_percent = 100;
  std::string lighting = "off", sun_azimuth = "45", sun_elevation = "35";
  bool hemisphere_explicit = false, hemisphere = true;
  bool hemisphere_gains_explicit = false;
  float hemisphere_sky_gain = 1.f, hemisphere_ground_gain = 1.f;
  bool sun_test_explicit = false;
  std::string sun_test_strength = "0", sun_test_ambient = "0",
              sun_test_disc_degrees = "0";
  bool sun_shadows_explicit = false, sun_shadows = false;
  bool dynamic_lighting_explicit = false, dynamic_lighting = false;
  bool water_detail_explicit = false, water_detail = false;
  bool cloud_detail_explicit = false, cloud_detail = false;
  // Ours (#895): rocket flames, nozzle lights and shaded trails; on unless a
  // launcher passes --cc-missile-exhaust 0.
  bool missile_exhaust_explicit = false, missile_exhaust = true;
  // Ours (#1283): brightens the 3D world for players who struggle with dark
  // scenes: "off", "low", "medium" or "high" (--cc-night-visibility).
  std::string night_visibility = "off";
  // Ours (#869): draws the world smaller and rebuilds it at full size from several
  // frames (--cc-upscaler off|fsr). It replaces the anti-aliasing of --cc-aa, which
  // still says what to use when the upscaler cannot run on this computer.
  std::string upscaler = "off";
  // native, quality, balanced or performance (--cc-upscale-mode).
  std::string upscale_mode = "quality";
  // 0 off to 1 strongest; unset lets the upscaler choose (--cc-upscale-sharpness).
  std::optional<float> upscale_sharpness;
  // Take FSR 3.1 even where FSR 4 would run (--cc-fsr-version 3).
  bool fsr3_only = false;
  // Ours (#1287): lights every outdoor campaign and Training mission as daytime
  // and raises interiors to near daylight (--cc-daytime-lighting 1). Needs
  // dynamic lighting; visual only.
  bool daytime_lighting = false;
  // Ours (#1049): opt-in catalog for enhanced explosions (--cc-enhanced-explosions);
  // nonempty is the sole opt-in, independent of dynamic lighting.
  std::string enhanced_explosions_catalog;
  // Ours (#939): a folder of explosion flipbook sheets (platform/blast_sheets.h)
  // for the modern blasts; data only (never an opt-in on its own).
  std::string blast_sheets;
  // Ours (#997): falling rain drops and splashes in the world in place of the
  // original screen streaks. An optional layer: off unless a launcher passes
  // --cc-world-rain 1 (when the effects pack is installed and switched on).
  bool world_rain_explicit = false, world_rain = false;
  // Ours (#997): water drops on the cockpit glass, with the world rain only.
  // Shelved by the owner (2026-12-12): off unless --cc-canopy-drops 1, so a
  // normal world-rain run pays nothing for them.
  bool canopy_drops = false;
  bool effect_lights = false, fixture_lights = false, mech_headlights = false;
  std::string effect_light_catalog, stock_headlights, headlight_bindings;
  std::optional<cc_mw3_re::thor_socket::Config> thor_socket;
  // Ours (#1262): the frame rate panel over the presented picture, off unless a
  // launcher passes --cc-performance-monitor 1.
  bool performance_monitor_explicit = false, performance_monitor = false;
  bool vsync_explicit = false, vsync = true;
  // vsync and vsync_explicit are intentionally excluded from empty() because plain SDL
  // supports vertical synchronization without requiring a Core Critical Vulkan backend.
  bool empty() const {
    return environment_packs.empty() && !environment_packs_explicit &&
           !environment && !sun_explicit && !sun_test_explicit &&
           display_mode == DisplayMode::automatic &&
           world_scale_percent == 100 &&
           !hemisphere_explicit && hemisphere && !hemisphere_gains_explicit &&
           hemisphere_sky_gain == 1.f && hemisphere_ground_gain == 1.f &&
           !sun_shadows_explicit && !dynamic_lighting_explicit && !water_detail_explicit &&
           !cloud_detail_explicit && !missile_exhaust_explicit && !world_rain_explicit &&
           !performance_monitor_explicit && night_visibility == "off" && !daytime_lighting &&
           upscaler == "off" &&
           enhanced_explosions_catalog.empty() && blast_sheets.empty() && !effect_lights && !fixture_lights &&
           !mech_headlights && effect_light_catalog.empty() &&
           stock_headlights.empty() && headlight_bindings.empty() &&
           !thor_socket.has_value() &&
           !render_thread && !pom && pom_quality == 0 && geometry == "legacy" && !geometry_debug_normals &&
           terrain_detail.empty() &&
           !lens_flare_explicit && mech_normals == "light" &&
           textures.empty() && models.empty() && normals.empty() &&
           materials.empty() && skins.empty() && cockpits.empty() && skin_catalog.empty() &&
           lighting == "off" && sun_azimuth == "45" &&
           sun_elevation == "35" && sun_test_strength == "0" &&
           sun_test_ambient == "0" && sun_test_disc_degrees == "0";
  }
};

class FrameRenderer : public platform::Render3D {
 public:
  virtual bool ok() const = 0;
  // #521: the renderer's figures for the minute health line, read on the
  // producer thread without waiting for the GPU. False when the backend has none.
  virtual bool health(sdlfe::HealthSnapshot&) { return false; }
  virtual void benchmark_load() {}
  virtual bool benchmark_ready() { return false; }
  virtual bool wait_benchmark_present(double) { return false; }
  virtual bool wait_benchmark_idle() { return true; }
  virtual void set_benchmark_time(double) {}
  virtual void set_benchmark_effects(unsigned, unsigned) {}
  virtual void benchmark_finish() {}
  // Unsupported recorders reject attachment explicitly. Null detach is safe.
  virtual void attach_editor(EditorUiSource* source) {
    if (source) throw std::invalid_argument("renderer: editor attachment unsupported");
  }
  virtual void detach_editor() { attach_editor(nullptr); }
  // Ours (#1315): the mech models and cockpits the next game session draws, when the mods change
  // without closing the program. Only between sessions, with no scene open. Throws when they
  // cannot be used; the program must then start again instead. A renderer without prepared
  // models has nothing to change.
  virtual void select_prepared_assets(const CoreCriticalAssets&) {}
  // Frontend canvases can be presented before a mission has a world camera.
  // Backends without world-light snapshots retain their existing scene behavior.
  virtual void begin_canvas_scene() { begin_scene(); }
  virtual void capture_next(const char* bmp_path) = 0;
  // Ours (#781): query before submitting photo legend/status; only the capture frame
  // omits them. A finished result must be consumed before another request is admitted.
  ScreenshotStatus request_png_capture(ScreenshotRequest request) {
    return png_capture_.request(std::move(request));
  }
  bool png_capture_pending() const { return png_capture_.needs_pixels(); }
  std::optional<ScreenshotResult> take_png_capture_result() { return png_capture_.take_result(); }
  virtual void set_photo_time_hold(bool) {}
  virtual void flush() = 0;
  // Optional canvases must discover deferred texture allocation failures before
  // submitting draws, so their CPU fallback can still use the render worker.
  virtual bool supports_gpu_menu_ripple() const { return false; }
  virtual void prepare_menu_ripple() {}
  virtual void apply_menu_ripple(const MenuRipplePass &) {}
  virtual void prepare_canvas_textures(const std::vector<int32_t> &) {}
  virtual void prepare_hud_textures(const std::vector<int32_t> &handles) {
    prepare_canvas_textures(handles);
  }

  // Every frame renderer knows its viewport, so it always returns true.
  bool viewport(int* x, int* y, int* w, int* h) const override = 0;
  virtual void set_shape(const FrameShape* shape) = 0;

 protected:
  // Ours (#781): readback stays on the producer; encoding receives owned pixels only.
  void capture_png_frame();
  void fail_png_capture(std::string error) { png_capture_.fail(std::move(error)); }
  virtual bool read_png_pixels(std::vector<uint32_t>* pixels, int* width, int* height) {
    return read_back(pixels, width, height);
  }

 private:
  ScreenshotCapture png_capture_;
};

class SdlRender3D : public FrameRenderer {
 public:
  SdlRender3D(SDL_GPUDevice* device, SDL_Window* window);
  ~SdlRender3D() override;
  void attach_editor(EditorUiSource* source) override;
  void detach_editor() override;
  bool ok() const override { return ok_; }
  const char* driver_name() const override;

  int32_t create_texture(int width, int height, const uint8_t* rgba, uint8_t type) override;
  int32_t create_screen_texture(int width, int height, const uint8_t* rgba) override;
  void set_mip_bias(float bias) override { mip_bias_ = bias; }
  void release_texture(int32_t handle) override;
  void update_texture(int32_t handle, int width, int height, const uint8_t* rgba) override;
  // Tests only: make every texture staging map fail, as an exhausted device would.
  static void fail_staging_for_test(bool fail);
  void set_viewport(int x, int y, int width, int height) override;
  void clear(bool color, uint8_t r, uint8_t g, uint8_t b) override;
  void begin_scene() override;
  void end_scene() override;
  void draw(platform::Primitive type, const platform::TLVertex* vertices, int count,
            const platform::DrawState& state) override;
  void set_fog_color(uint8_t r, uint8_t g, uint8_t b) override;
  void present() override;
  bool read_back(std::vector<uint32_t>* argb, int* width, int* height) override;
  bool hold_frame() override;
  bool restore_frame() override;
  void drop_frame() override;

  // Saves the next presented frame as a BMP instead of showing it.
  void capture_next(const char* bmp_path) override { capture_path_ = bmp_path; }
  // Draws what is collected so far (outside a scene), so a 2D layer goes on top.
  void flush() override {
    if (!runs_.empty()) end_scene();
  }
  bool viewport(int* x, int* y, int* w, int* h) const override { return *x = vx_, *y = vy_, *w = vw_, *h = vh_, true; }

  void set_shape(const FrameShape* s) override { shape_ = s; }

  // Ours: drawn on the swapchain after the game's frame is put there (the game
  // editor's ImGui, editor_imgui.h). Not in a capture: shots show the game alone.
  std::function<void(SDL_GPUCommandBuffer*, SDL_GPUTexture*, Uint32, Uint32)> overlay;
  // Ours: run first in present(), before the frame is put on the window (the in-game setup menu's frame()).
  std::function<void()> before_present;
  // FIX (A), BT-53: the graphics device lost (docs/fixes.md); nothing is drawn after it. Called once, with the reason.
  std::function<void(const std::string& reason)> on_gpu_lost;
  bool gpu_lost() const { return lost_; }
  // The device probe's fence query (SDL_QueryGPUFence); the test's seam.
  bool (*query_fence)(SDL_GPUDevice*, SDL_GPUFence*) = SDL_QueryGPUFence;
  // Ours: a picture over the whole window, one to one, blended by its straight alpha (the in-game setup menu,
  // rekit/sdl/game_menu.h). Kept until clear_layer(); uploaded again only when `serial` changes. In a capture too.
  void set_layer(const void* rgba, int width, int height, int pitch, uint64_t serial);
  void clear_layer() { layer_px_ = nullptr; }
  bool has_layer() const { return layer_px_ != nullptr; }

 private:
  int32_t make_texture(int width, int height, const uint8_t* rgba, bool mips);
  // The image, and with `mips` its levels (platform/mipmaps.h), into t.
  // Ours (#781): PNG download checks GPU failures without altering legacy BMP readback.
  bool read_png_pixels(std::vector<uint32_t>* pixels, int* width, int* height) override;
  // False when the staging buffer could not be created or mapped; nothing was uploaded then.
  bool upload(SDL_GPUTexture* t, int width, int height, const uint8_t* rgba, bool mips);
  struct Run {
    platform::DrawState state;
    uint32_t first, count;
    // FIX (A): FOGCOLOR as it was at these draws, as Direct3D applies it per
    // draw (a saturated light's colour on its polygons only; W20).
    float fog[3];
  };
  SDL_GPUGraphicsPipeline* pipeline(const platform::DrawState& s, bool textured);
  SDL_GPUSampler* sampler(uint8_t u, uint8_t v, bool nearest);
  void ensure_depth(uint32_t w, uint32_t h);
  void ensure_buffer(uint32_t bytes);
  bool ensure_frame();
  bool alive();                     // false once the device is lost (BT-53)
  void lose(const char* seen);
  void submit(SDL_GPUCommandBuffer* cmd);  // SDL_SubmitGPUCommandBuffer, a failure checked against alive()
  SDL_GPUFence* alive_fence_ = nullptr;   // signalled once at the start; a lost device's reads otherwise
  bool lost_ = false;

  // The main attachment guard clears this borrow before destroying its source.
  EditorUiSource* editor_source_ = nullptr;
  const SDL_ThreadID editor_thread_ = SDL_GetCurrentThreadID();
  SDL_GPUDevice* dev_;
  SDL_Window* window_;
  bool ok_ = false;
  SDL_GPUTextureFormat color_format_ = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
  SDL_GPUShader* vs_ = nullptr;
  SDL_GPUShader* fs_tex_ = nullptr;
  SDL_GPUShader* fs_flat_ = nullptr;
  std::map<uint32_t, SDL_GPUGraphicsPipeline*> pipelines_;
  std::map<uint32_t, SDL_GPUSampler*> samplers_;
  std::vector<SDL_GPUTexture*> textures_;
  std::vector<bool> mipped_;  // each texture's: made with its levels
  std::vector<uint64_t> tex_bytes_;  // each live texture's size with its levels (0 once released), for the count
  uint64_t presents_ = 0;
  // Slow frames to mw3.log (ours, issue #2): the shown frames' spacing and the wait for the swapchain in it.
  uint64_t slow_last_ = 0, slow_sum_ = 0, slow_wait_ = 0;
  int slow_n_ = 0, slow_said_ = 0;
  SDL_GPUCommandBuffer* upload_cmd_ = nullptr;  // texture uploads recorded, not submitted yet (issue #7)
  int upload_n_ = 0;
  void flush_uploads();  // submitted: before anything that may draw with them
  uint64_t n_batches_ = 0, n_scenes_ = 0, n_uploads_ = 0, upload_bytes_ = 0, n_readbacks_ = 0, n_holds_ = 0;  // since the last count
  float mip_bias_ = 0.0f;     // set_mip_bias, to the shader (fog.w): Metal ignores the sampler's bias
  SDL_GPUTexture* depth_ = nullptr;
  uint32_t depth_w_ = 0, depth_h_ = 0;
  SDL_GPUBuffer* vbuf_ = nullptr;
  uint32_t vbuf_size_ = 0;
  // The upload staging buffers, kept and cycled (performance.md): textures', vertices'.
  struct Staging {
    SDL_GPUTransferBuffer* buf = nullptr;
    uint32_t size = 0;
    uint32_t used = 0;  // textures': bytes written since the last cycle
  };
  Staging tex_staging_, vert_staging_;
  void* map_staging(Staging& s, uint32_t bytes);  // mapped, cycled when the GPU may still read it
  void note_frame_time(Uint64 wait_from);
  void* map_tex_staging(uint32_t bytes, uint32_t* offset);  // the next free part, cycled when full
  std::vector<platform::TLVertex> vertices_;
  std::vector<Run> runs_;
  int vx_ = 0, vy_ = 0, vw_ = 640, vh_ = 480;
  bool clear_color_ = true;
  bool clear_pending_ = true;
  bool frame_new_ = true;  // frame_ was just made: nothing has defined its pixels
  SDL_GPUTexture* frame_ = nullptr;  // the back buffer
  SDL_GPUTexture* held_ = nullptr;   // a shown frame kept (hold_frame), the back buffer's size
  // A hidden window's last frame (no swapchain to wait on): waited for before
  // the next is submitted, so a slow GPU (software Vulkan) cannot fall behind
  // by many frames, each holding cycled staging buffers (docs/linux.md).
  SDL_GPUFence* last_frame_ = nullptr;
  Uint32 held_w_ = 0, held_h_ = 0;
  Uint32 frame_w_ = 0, frame_h_ = 0;
  float clear_rgb_[3] = {0, 0, 0};
  float fog_rgb_[3] = {0, 0, 0};
  const char* capture_path_ = nullptr;
  // The layer (set_layer): the caller's pixels for this present, and its texture on the GPU.
  void draw_layer(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, Uint32 w, Uint32 h);
  void layer_over(std::vector<uint32_t>& argb, int w, int h) const;
  const uint8_t* layer_px_ = nullptr;
  int layer_w_ = 0, layer_h_ = 0, layer_pitch_ = 0;
  uint64_t layer_serial_ = 0, layer_uploaded_ = ~0ull;
  SDL_GPUTexture* layer_tex_ = nullptr;
  Uint32 layer_tex_w_ = 0, layer_tex_h_ = 0;
  SDL_GPUTransferBuffer* layer_staging_ = nullptr;
  uint32_t layer_staging_size_ = 0;
  SDL_GPUBuffer* layer_vbuf_ = nullptr;
  SDL_GPUGraphicsPipeline* layer_pipeline_ = nullptr;
  SDL_GPUSampler* layer_sampler_ = nullptr;
  const FrameShape* shape_ = nullptr;  // the frame's shape in the window (null: the whole window)
  FitRect fit_;                        // where the back buffer goes in the window's pixels
};

}  // namespace sdlfe
