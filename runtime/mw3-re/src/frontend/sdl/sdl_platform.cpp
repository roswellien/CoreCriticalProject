#include "gamez/zmodel/gmod_fog.h"
#include "frontend/sdl/sdl_platform.h"
#include "gamez/zclass/visual_distance.h"
#include "upgrades/game_boxes.h"

#ifdef CC_MW3_RE_ADAPTER
#include "frontend/core_critical/frame_renderer.hpp"
#include <exception>
#endif

#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/menu_sprites.h"
#include "gamez/zrender/zrndr_blit.h"
#include "gamez/zgame/zgameapp.h"
#include "gamez/zsound/zsnd_cd.h"
#include "gamez/zutil/zfix.h"

namespace sdlfe {

bool SdlWindow::open_benchmark(int width, int height, bool fullscreen) {
  fullscreen_ = fullscreen;
  window_ = SDL_CreateWindow("MechWarrior 3 - Loading benchmark", width, height,
                             SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN);
  if (!window_) return false;
  show();
  return true;
}

bool SdlWindow::init(bool hidden_for_good, SDL_Window* adopt, RendererBackend backend,
                     const CoreCriticalQuality& quality, const CoreCriticalAssets& assets) {
  if (backend == RendererBackend::sdl && quality.draw_distance != 800)
    return std::fprintf(stderr,
                        "mw3: --cc-draw-distance requires a Core Critical Vulkan backend\n"),
           false;
  zcls::set_visual_far_request(quality.draw_distance);
  zmod::set_render_fog_distance(quality.fog_distance);
  if (backend == RendererBackend::sdl &&
      (quality.antialiasing != "off" || quality.anisotropy != "1" || !assets.empty()))
    return std::fprintf(stderr, "mw3: Core Critical quality requires a Core Critical Vulkan backend\n"), false;
  hidden_ = hidden_for_good;
  if (backend != RendererBackend::sdl) {
#ifdef CC_MW3_RE_ADAPTER
    if (adopt) return std::fprintf(stderr, "mw3: Core Critical Vulkan requires its own window\n"), false;
    auto flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE;
    if (backend == RendererBackend::core_critical_wsi) flags |= SDL_WINDOW_VULKAN;
    if (!window_) window_ = SDL_CreateWindow("MechWarrior 3", 1280, 960, flags);
    if (!window_) return std::fprintf(stderr, "mw3: SDL_CreateWindow: %s\n", SDL_GetError()), false;
    try {
      render_ = cc_mw3_re::make_renderer(window_, backend, quality, assets);
      render_->set_shape(&shape_);
      return render_->ok();
    } catch (const std::exception& error) {
      return std::fprintf(stderr, "mw3: Core Critical Vulkan setup: %s\n", error.what()), false;
    }
#else
    return std::fprintf(stderr, "mw3: this build has no Core Critical Vulkan adapter\n"), false;
#endif
  }
  // Metal, Direct3D 12 or Vulkan (SPIR-V only where the build has it).
  SDL_GPUShaderFormat formats = SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_DXIL;
#if defined(MW3_HAVE_SPIRV)
  formats |= SDL_GPU_SHADERFORMAT_SPIRV;
#endif
  // MW3_GPU_DEBUG=1 (ours): the backend's validation (the D3D12 debug layer, Vulkan's validation layers, Metal's
  // checks) where the system has it, its findings in the log; for players' graphics reports, never on by default.
  const char* debug_env = std::getenv("MW3_GPU_DEBUG");
  const bool debug = debug_env && *debug_env && std::strcmp(debug_env, "0") != 0;
  device_ = SDL_CreateGPUDevice(formats, debug, nullptr);
  if (!device_ && debug) {
    std::printf("mw3: GPU: no device with validation (%s); without it\n", SDL_GetError());
    device_ = SDL_CreateGPUDevice(formats, false, nullptr);
  }
  if (!device_) return std::fprintf(stderr, "mw3: SDL_CreateGPUDevice: %s\n", SDL_GetError()), false;
  // Which card and driver (ours, issues #2, #5, #17): a player's log says what the game draws with.
  const SDL_PropertiesID gp = SDL_GetGPUDeviceProperties(device_);
  auto prop = [gp](const char* name) {
    const char* v = gp ? SDL_GetStringProperty(gp, name, nullptr) : nullptr;
    return std::string(v && *v ? v : "?");
  };
  // Named apart from the function's own backend (Core Critical's renderer choice).
  const char* sdl_driver = SDL_GetGPUDeviceDriver(device_);
  std::string driver;  // Vulkan and D3D12 say; Metal does not
  for (const char* k : {SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING,
                        SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING})
    if (const std::string v = prop(k); v != "?") driver += " " + v;
  std::printf("mw3: GPU: %s; driver%s; SDL GPU %s%s\n", prop(SDL_PROP_GPU_DEVICE_NAME_STRING).c_str(),
              driver.empty() ? " not given" : driver.c_str(), sdl_driver ? sdl_driver : "?", debug ? ", validation asked for (where its layer is installed)" : "");
  window_ = adopt ? adopt : SDL_CreateWindow("MechWarrior 3", 1280, 960, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
  if (adopt) std::printf("mw3: the game took the launcher's window\n");
  if (!window_) return std::fprintf(stderr, "mw3: SDL_CreateWindow: %s\n", SDL_GetError()), false;
  if (!SDL_ClaimWindowForGPUDevice(device_, window_))
    return std::fprintf(stderr, "mw3: SDL_ClaimWindowForGPUDevice: %s\n", SDL_GetError()), false;
  // Diagnostic only: compare backend throughput without the default vblank cap.
  const char* immediate = SDL_getenv("MW3_BENCHMARK_IMMEDIATE");
  if (immediate && std::strcmp(immediate, "1") == 0) {
    if (!SDL_WindowSupportsGPUPresentMode(device_, window_, SDL_GPU_PRESENTMODE_IMMEDIATE) ||
        !SDL_SetGPUSwapchainParameters(device_, window_, SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                                      SDL_GPU_PRESENTMODE_IMMEDIATE)) {
      std::fprintf(stderr, "mw3 benchmark: immediate presentation unavailable: %s\n", SDL_GetError());
      return false;
    }
    std::printf("mw3 benchmark: backend=%s adapter=%s present=immediate\n",
                SDL_GetGPUDeviceDriver(device_),
                SDL_GetStringProperty(SDL_GetGPUDeviceProperties(device_), SDL_PROP_GPU_DEVICE_NAME_STRING, "unknown"));
  } else if (!hidden_ && !assets.vsync) {
    SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
    if (SDL_WindowSupportsGPUPresentMode(device_, window_, SDL_GPU_PRESENTMODE_IMMEDIATE)) {
      mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
    } else if (SDL_WindowSupportsGPUPresentMode(device_, window_, SDL_GPU_PRESENTMODE_MAILBOX)) {
      mode = SDL_GPU_PRESENTMODE_MAILBOX;
    }
    // VSync off is a preference, not a requirement: without a supported mode, or
    // when the driver refuses it, SDL's default vsync swapchain stays.
    if (mode == SDL_GPU_PRESENTMODE_VSYNC)
      std::fprintf(stderr, "mw3: vsync off unavailable on this display, keeping vsync\n");
    else if (!SDL_SetGPUSwapchainParameters(device_, window_, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode))
      std::fprintf(stderr, "mw3: vsync off unavailable, keeping vsync: %s\n", SDL_GetError());
  }
  render_ = std::make_unique<SdlRender3D>(device_, window_);
  render_->set_shape(&shape_);
  return render_->ok();
}

SdlWindow::~SdlWindow() {
  render_.reset();
  if (device_ && window_) SDL_ReleaseWindowFromGPUDevice(device_, window_);
  if (window_) SDL_DestroyWindow(window_);
  if (device_) SDL_DestroyGPUDevice(device_);
}

uint32_t SdlWindow::create(const std::string& title, int width, int height) {
  if (!window_) return 0;
  if (render_) render_->drain();
  windowed_w_ = width, windowed_h_ = height;
  if (fullscreen_) return SDL_SetWindowTitle(window_, title.empty() ? "MechWarrior 3" : title.c_str()), kHwnd;
  SDL_SetWindowSize(window_, width, height);
  SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  SDL_SyncWindow(window_);  // X11 and Wayland apply a size later: the next frame's is this one (docs/linux.md)
  if (!title.empty()) SDL_SetWindowTitle(window_, title.c_str());
  return kHwnd;
}
void SdlWindow::set_title(const std::string& title) {
  if (window_) SDL_SetWindowTitle(window_, title.c_str());
}
void SdlWindow::show() {
  if (!window_ || hidden_) return;
  if (render_) render_->drain();
  if (fullscreen_) SDL_SetWindowFullscreen(window_, true), SDL_SyncWindow(window_);
  // Brought forward and given the keyboard (the Mac's app activated, as SDL
  // does by default; Windows' foreground taken even from another process),
  // so the game is not left waiting for a click (the launcher's window too).
  SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
  SDL_ShowWindow(window_), SDL_RaiseWindow(window_);
}
// The display rect the game draws: with any_resolution its shape is kept
// (pillarboxed in a window of another shape), and a window opened without
// --window takes it (sdl_fit.h default_window).
void SdlWindow::frame_size(int width, int height, int canvas_w, int canvas_h) {
  if (render_) render_->drain();
  shape_.frame_w = width, shape_.frame_h = height;
  shape_.canvas_w = canvas_w, shape_.canvas_h = canvas_h;
  shape_.fit = zfix::options().any_resolution;
  int w = 0, h = 0;
  if (!compute_auto_window_size(shape_, &w, &h)) return;
  int cur_w = 0, cur_h = 0;
  if (SDL_GetWindowSize(window_, &cur_w, &cur_h) && cur_w == w && cur_h == h) return;
  SDL_SetWindowSize(window_, w, h);
  SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  SDL_SyncWindow(window_);
}
bool SdlWindow::compute_auto_window_size(const FrameShape& shape, int* w, int* h) const {
  if (!window_) return false;
  int usable_w = 0, usable_h = 0;
  if (!hidden_) {
    SDL_Rect usable{};
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
    if (SDL_GetDisplayUsableBounds(display ? display : SDL_GetPrimaryDisplay(), &usable) &&
        usable.w > 0 && usable.h > 0) {
      usable_w = usable.w;
      usable_h = usable.h;
    }
  }
  return prospective_auto_window_size(shape, auto_size_, fullscreen_, hidden_, usable_w, usable_h, w, h);
}
void SdlWindow::inside_usable(int* w, int* h) const {
  SDL_Rect usable{};
  const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
  if (SDL_GetDisplayUsableBounds(display ? display : SDL_GetPrimaryDisplay(), &usable) &&
      usable.w > 0 && usable.h > 0) {
    clamp_to_usable_bounds(usable.w, usable.h, w, h);
  }
}
bool SdlWindow::drawable_size(int* width, int* height) const {
  if (!window_) return false;
  int w = 0, h = 0;
  if (!SDL_GetWindowSizeInPixels(window_, &w, &h) || w <= 0 || h <= 0) return false;
  if (width) *width = w;
  if (height) *height = h;
  return true;
}
bool SdlWindow::prospective_drawable_size(int frame_w, int frame_h, int canvas_w, int canvas_h,
                                          int* drawable_w, int* drawable_h) const {
  if (!window_) return false;
  FrameShape prospective = shape_;
  prospective.frame_w = frame_w;
  prospective.frame_h = frame_h;
  prospective.canvas_w = canvas_w;
  prospective.canvas_h = canvas_h;
  prospective.fit = zfix::options().any_resolution;
  prospective.menu = false;
  int point_w = 0, point_h = 0;
  if (compute_auto_window_size(prospective, &point_w, &point_h)) {
    float density = SDL_GetWindowPixelDensity(window_);
    if (!(density > 0.0f) || !std::isfinite(density)) {
      int cur_w = 0, cur_h = 0, cur_pw = 0, cur_ph = 0;
      if (SDL_GetWindowSize(window_, &cur_w, &cur_h) &&
          SDL_GetWindowSizeInPixels(window_, &cur_pw, &cur_ph) &&
          cur_w > 0 && cur_pw > 0) {
        density = static_cast<float>(cur_pw) / static_cast<float>(cur_w);
      } else {
        density = 1.0f;
      }
    }
    scale_window_points_to_pixels(point_w, point_h, density, drawable_w, drawable_h);
    return (!drawable_w || *drawable_w > 0) && (!drawable_h || *drawable_h > 0);
  }
  return drawable_size(drawable_w, drawable_h);
}
platform::Window::FrameState SdlWindow::save_frame_state() const {
  FrameState state{};
  state.frame_w = shape_.frame_w;
  state.frame_h = shape_.frame_h;
  state.canvas_w = shape_.canvas_w;
  state.canvas_h = shape_.canvas_h;
  state.fit = shape_.fit;
  if (window_) {
    SDL_GetWindowSize(window_, &state.window_w, &state.window_h);
    SDL_GetWindowPosition(window_, &state.window_x, &state.window_y);
  }
  state.valid = true;
  return state;
}
void SdlWindow::restore_frame_state(const FrameState& state) {
  if (!state.valid) return;
  if (render_) render_->drain();
  shape_.frame_w = state.frame_w;
  shape_.frame_h = state.frame_h;
  shape_.canvas_w = state.canvas_w;
  shape_.canvas_h = state.canvas_h;
  shape_.fit = state.fit;
  if (!window_ || fullscreen_ || state.window_w <= 0 || state.window_h <= 0) return;
  int cur_w = 0, cur_h = 0;
  if (SDL_GetWindowSize(window_, &cur_w, &cur_h) &&
      cur_w == state.window_w && cur_h == state.window_h)
    return;
  SDL_SetWindowSize(window_, state.window_w, state.window_h);
  SDL_SetWindowPosition(window_, state.window_x, state.window_y);
  SDL_SyncWindow(window_);
}
// FIX (B): a first start (no InGameVMode saved) plays at the desktop's size,
// in points as the frame is (resolution.md, the first start).
bool SdlWindow::first_start_size(int* w, int* h) {
  if (!window_ || !first_start_desktop_) return false;
  SDL_DisplayID d = SDL_GetDisplayForWindow(window_);
  const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(d ? d : SDL_GetPrimaryDisplay());
  if (!m || m->w <= 0 || m->h <= 0) return false;
  *w = m->w, *h = m->h;
  return true;
}
bool SdlWindow::launch_size(int* w, int* h) {
  if (launch_w_ <= 0 || launch_h_ <= 0) return false;
  *w = launch_w_, *h = launch_h_;
  return true;
}
void SdlWindow::switch_fullscreen(bool on) {
  if (!window_ || hidden_ || on == fullscreen_) return;
  if (render_) render_->drain();
  fullscreen_ = on;
  if (on) {
    SDL_SetWindowFullscreen(window_, true);
  } else {
    SDL_SetWindowFullscreen(window_, false);
    int w = windowed_w_, h = windowed_h_;
    if (shape_.fit && auto_size_) default_window(shape_, &w, &h);
    inside_usable(&w, &h);
    SDL_SetWindowSize(window_, w, h);
    SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  }
  SDL_SyncWindow(window_);
}
void SdlWindow::client_size(int* width, int* height) {
  *width = *height = 0;
  if (window_) SDL_GetWindowSize(window_, width, height);
}

namespace {
uint32_t rgba_of(uint16_t p, bool rgb565) {
  const int r = rgb565 ? p >> 11 : (p >> 10) & 31, g = rgb565 ? (p >> 5) & 63 : ((p >> 5) & 31) << 1, b = p & 31;
  return static_cast<uint32_t>(r << 3 | r >> 2) | static_cast<uint32_t>(g << 2 | g >> 4) << 8 |
         static_cast<uint32_t>(b << 3 | b >> 2) << 16 | 0xff000000u;
}
// rgba_of for every 16-bit value, made once a format (performance.md).
const uint32_t* rgba_table(bool rgb565) {
  static const std::vector<uint32_t> t565 = [] {
    std::vector<uint32_t> t(65536);
    for (uint32_t p = 0; p < 65536; ++p) t[p] = rgba_of(static_cast<uint16_t>(p), true);
    return t;
  }();
  static const std::vector<uint32_t> t555 = [] {
    std::vector<uint32_t> t(65536);
    for (uint32_t p = 0; p < 65536; ++p) t[p] = rgba_of(static_cast<uint16_t>(p), false);
    return t;
  }();
  return rgb565 ? t565.data() : t555.data();
}
// The layer is premultiplied (its sharp scaling blends with the key's clear texels).
uint32_t premultiplied(uint32_t rgba, uint32_t a) {
  uint32_t out = a << 24;
  for (int c = 0; c < 24; c += 8) out |= ((rgba >> c & 0xffu) * a + 127) / 255 << c;
  return out;
}
}  // namespace

uint32_t SdlScreen2D::rgba(uint16_t pixel, bool rgb565) { return rgba_table(rgb565)[pixel]; }

// The 16-bit pixels as RGBA8 into the layer's texture; `key` pixels (when
// keyed) transparent, blended ones (`alpha`, zrndr::LayerCover) see-through.
void SdlScreen2D::upload(const uint16_t* pixels, int width, int height, int pitch, bool rgb565, bool keyed,
                         uint16_t key, const uint8_t* alpha, const uint16_t* colour) {
  bool changed = !native_texture_current_ || texture_ < 0 || tw_ != width || th_ != height;
  rgba_.resize(static_cast<size_t>(width) * height * 4);
  const uint32_t* table = rgba_table(rgb565);
  for (int y = 0; y < height; ++y) {
    const uint16_t* row = reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(pixels) + y * pitch);
    auto* o = reinterpret_cast<uint32_t*>(&rgba_[static_cast<size_t>(y) * width * 4]);
    const size_t at = static_cast<size_t>(y) * (pitch / 2);
    for (int x = 0; x < width; ++x) {
      uint32_t converted = keyed && row[x] == key ? 0u : table[row[x]];
      if (alpha && alpha[at + x] && colour[at + x] == row[x])
        converted = premultiplied(converted, alpha[at + x]);
      if (o[x] != converted) changed = true;
      o[x] = converted;
    }
  }
  // Unsupported effects can leave identical shadow frames. Reuse their texture too, while
  // comparing final bytes so color-key, format and cover-alpha changes cannot leave stale pixels.
  if (!changed) {
    menu_composer_.invalidate_cache();
    return;
  }
  native_texture_current_ = false;
  if (texture_ < 0 || tw_ != width || th_ != height) {
    if (texture_ >= 0) render_->release_texture(texture_);
    texture_ = -1;
    texture_ = render_->create_screen_texture(width, height, rgba_.data());
    tw_ = width, th_ = height;
  } else {
    render_->update_texture(texture_, width, height, rgba_.data());
  }
  native_texture_current_ = texture_ >= 0;
  // Overlay uploads share texture_ with the cached HD menu background. Even
  // an equal-sized upload replaces its contents, so the next menu frame must
  // rebuild the composer cache before it can reuse this texture.
  menu_composer_.invalidate_cache();
}

bool SdlScreen2D::layer_empty(const uint16_t* pixels, int width, int height, int pitch, uint16_t key) {
  uint64_t k4 = key;
  k4 |= k4 << 16, k4 |= k4 << 32;
  for (int y = 0; y < height; ++y) {
    const uint16_t* row = pixels + static_cast<size_t>(y) * (pitch / 2);
    int x = 0;
    for (; x + 4 <= width; x += 4) {  // four pixels a step
      uint64_t v;
      std::memcpy(&v, row + x, 8);
      if (v != k4) return false;
    }
    for (; x < width; ++x)
      if (row[x] != key) return false;
  }
  return true;
}

namespace {
// Presentation must not leak host rounding or exception flags into guest code.
class FloatScope {
  public:
    FloatScope() {
        std::feholdexcept(&saved_);
        std::fesetround(FE_TONEAREST);
    }
    ~FloatScope() { std::fesetenv(&saved_); }

  private:
    std::fenv_t saved_{};
};

void log_native_menu_fallback() {
    static bool logged = false;
    if (logged)
        return;
    logged = true;
    std::fprintf(stderr,
                 "mw3: menu background inputs or composition unavailable; using native frame\n");
}

void draw_menu_quad(FrameRenderer& renderer, const platform::MenuBackgroundLayerRect& rect,
                    const platform::MenuBackgroundUvRect& uv, const platform::DrawState& state) {
  const float right = rect.x + rect.width, bottom = rect.y + rect.height;
  const platform::TLVertex quad[4] = {
      {rect.x, rect.y, 1, 1, 0xffffffffu, 0xff000000u, uv.u0, uv.v0},
      {right, rect.y, 1, 1, 0xffffffffu, 0xff000000u, uv.u1, uv.v0},
      {right, bottom, 1, 1, 0xffffffffu, 0xff000000u, uv.u1, uv.v1},
      {rect.x, bottom, 1, 1, 0xffffffffu, 0xff000000u, uv.u0, uv.v1}};
  renderer.draw(platform::Primitive::kFan, quad, 4, state);
}

// Scope the output canvas to this presentation only; world and input retain
// their original shape. Native maps keep their fitted destination; only the
// repeating background extends beyond it to cover the window.
class MenuCanvasScope {
 public:
  MenuCanvasScope(FrameRenderer& renderer, const FrameShape* previous, bool cover,
                  bool frontend_canvas = true)
      : renderer_(renderer), previous_(previous), cover_(cover),
        frontend_canvas_(&renderer_, frontend_canvas) {
    if (cover_) renderer_.set_shape(&shape_);
  }
  void finish() {
    if (cover_) {
      cover_ = false;
      renderer_.set_shape(previous_);
    }
    frontend_canvas_.restore();
  }
  ~MenuCanvasScope() {
    if (cover_) renderer_.set_shape(previous_);
  }
 private:
  FrameRenderer& renderer_;
  const FrameShape* previous_;
  bool cover_;
  FrameShape shape_;
  platform::FrontendCanvasScope frontend_canvas_;
};

// Runtime escape hatch for live GPU menu presentation. The HD menu is the default (owner
// decision, 2026-11-20); the old Stage C compositor/native presentation stays available:
//   MW3_MENU_GPU=0 (or false/off/no) -> disable live GPU menu replay (escape hatch)
//   unset, 1 or any other value      -> live GPU menu replay
// Only an explicit "off" value disables it, so a typo cannot silently drop players back to
// the old path.
int mw3_menu_gpu_env() {
  const char* value = SDL_getenv("MW3_MENU_GPU");
  if (!value || !*value) value = std::getenv("MW3_MENU_GPU");
  if (!value || !*value) return 1;
  const bool explicitly_off = std::strcmp(value, "0") == 0 ||
                              SDL_strcasecmp(value, "false") == 0 ||
                              SDL_strcasecmp(value, "off") == 0 || SDL_strcasecmp(value, "no") == 0;
  return explicitly_off ? 0 : 1;
}

struct ClippedMenuBlit {
  int32_t dx0, dy0, dx1, dy1;
};

int64_t wrap_menu_coord(int64_t value, int64_t extent) {
  const int64_t rem = value % extent;
  return rem < 0 ? rem + extent : rem;
}

// Validates that all recorded menu background blits come from a valid unkeyed
// opaque source, agree on a single wrapped affine offset modulo the source
// texture dimensions, and cover 100% of the menu frame without gaps.
bool validate_live_menu_background_uv(const platform::MenuBackgroundImage& hd_background,
                                      const zimg::Texture* source,
                                      const std::vector<zrndr::MenuBackgroundBlit>& blits,
                                      int frame_width, int frame_height,
                                      unsigned bound_texture_width, unsigned bound_texture_height,
                                      platform::MenuBackgroundUvRect* out_uv) {
  if (!out_uv || blits.empty() || !source || !source->pixels || source->palette || source->alpha ||
      (source->flags & zimg::kAlpha) != 0 || source->width <= 0 || source->width > 16384 ||
      source->height <= 0 || source->width_again < source->width || frame_width <= 0 ||
      frame_height <= 0)
    return false;
  if (!hd_background.width || !hd_background.height || !hd_background.source_width ||
      !hd_background.source_height ||
      std::max({hd_background.width, hd_background.height, hd_background.source_width,
                hd_background.source_height}) > 16384 ||
      uint64_t(hd_background.width) * hd_background.source_height !=
          uint64_t(hd_background.height) * hd_background.source_width ||
      uint64_t(hd_background.width) * hd_background.height * 3 != hd_background.rgb.size() ||
      source->height != int(hd_background.source_height))
    return false;

  std::vector<ClippedMenuBlit> rects;
  rects.reserve(blits.size());
  std::vector<int32_t> xs{0, frame_width};
  std::vector<int32_t> ys{0, frame_height};
  int64_t origin_x = -1, origin_y = -1;

  for (const auto& blit : blits) {
    if (blit.width <= 0 || blit.height <= 0) continue;
    int64_t sx0 = blit.source_x, sy0 = blit.source_y;
    int64_t dx0 = blit.destination_x, dy0 = blit.destination_y;
    int64_t dx1 = dx0 + blit.width, dy1 = dy0 + blit.height;
    if (sx0 < 0) {
      dx0 -= sx0;
      sx0 = 0;
    }
    if (sy0 < 0) {
      dy0 -= sy0;
      sy0 = 0;
    }
    if (dx0 < 0) {
      sx0 -= dx0;
      dx0 = 0;
    }
    if (dy0 < 0) {
      sy0 -= dy0;
      dy0 = 0;
    }
    dx1 = std::min<int64_t>(dx1, frame_width);
    dy1 = std::min<int64_t>(dy1, frame_height);
    dx1 = std::min<int64_t>(dx1, dx0 + source->width - sx0);
    dy1 = std::min<int64_t>(dy1, dy0 + source->height - sy0);
    if (dx0 >= dx1 || dy0 >= dy1) continue;

    const int64_t candidate_ox = wrap_menu_coord(sx0 - dx0, source->width);
    const int64_t candidate_oy = wrap_menu_coord(sy0 - dy0, source->height);
    if (origin_x < 0) {
      origin_x = candidate_ox;
      origin_y = candidate_oy;
    } else if (candidate_ox != origin_x || candidate_oy != origin_y) {
      return false;
    }
    rects.push_back({static_cast<int32_t>(dx0), static_cast<int32_t>(dy0),
                     static_cast<int32_t>(dx1), static_cast<int32_t>(dy1)});
    xs.push_back(static_cast<int32_t>(dx0));
    xs.push_back(static_cast<int32_t>(dx1));
    ys.push_back(static_cast<int32_t>(dy0));
    ys.push_back(static_cast<int32_t>(dy1));
  }
  if (rects.empty() || rects.size() > 64) return false;

  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
  std::sort(ys.begin(), ys.end());
  ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
  if (xs.front() != 0 || xs.back() != frame_width || ys.front() != 0 || ys.back() != frame_height)
    return false;

  for (size_t yi = 0; yi + 1 < ys.size(); ++yi) {
    const int32_t y0 = ys[yi], y1 = ys[yi + 1];
    for (size_t xi = 0; xi + 1 < xs.size(); ++xi) {
      const int32_t x0 = xs[xi], x1 = xs[xi + 1];
      bool cell_covered = false;
      for (const auto& r : rects) {
        if (r.dx0 <= x0 && r.dx1 >= x1 && r.dy0 <= y0 && r.dy1 >= y1) {
          cell_covered = true;
          break;
        }
      }
      if (!cell_covered) return false;
    }
  }

  const unsigned tex_w = bound_texture_width > 0 ? bound_texture_width : hd_background.width;
  const unsigned tex_h = bound_texture_height > 0 ? bound_texture_height : hd_background.height;
  *out_uv = platform::menu_background_uv_rect(
      hd_background, origin_x, origin_y, frame_width, frame_height,
      static_cast<unsigned>(source->width), static_cast<unsigned>(source->height), tex_w, tex_h);
  return out_uv->u1 > out_uv->u0 && out_uv->v1 > out_uv->v0;
}
}  // namespace

void draw_menu_background_gpu(FrameRenderer& renderer, int32_t background_texture,
                              const MenuBackgroundGpuTextures& textures,
                              const platform::MenuBackgroundGpuLayers& layers,
                              const platform::MenuBackgroundLayerRect& rectangle,
                              const platform::MenuBackgroundLayerRect* background_rectangle) {
  bool textures_valid = background_texture >= 0;
  for (unsigned map = 0; map < platform::kMenuGpuMapCount; ++map)
    if (layers.used[map] && textures[map] < 0) textures_valid = false;
  if (layers.status != platform::MenuBackgroundGpuStatus::kReady || !textures_valid)
    throw std::runtime_error("Menu GPU draw requires prepared layers and valid textures");
  platform::DrawState state;
  state.depth_write = false;
  state.depth_always = state.sharp = true;
  state.texture = background_texture;
  state.filter = platform::TextureFilter::kLinear;
  renderer.begin_canvas_scene();
  const auto background = background_rectangle ? *background_rectangle : rectangle;
  const auto background_uv = platform::menu_background_extend_uv(layers.uv, rectangle, background);
  draw_menu_quad(renderer, background, background_uv, state);
  // The maps are frame pixels: clamped, unfiltered, one texel per native pixel. Each pass's
  // blend is listed with platform::MenuBackgroundGpuMap.
  state.address_u = state.address_v = 3;
  state.filter = platform::TextureFilter::kNearest;
  state.blend = true;
  const platform::MenuBackgroundUvRect full{0, 0, 1, 1};
  const auto draw_map = [&](unsigned map, void (*select_blend)(platform::DrawState&)) {
    if (!layers.used[map]) return;
    platform::DrawState pass = state;
    select_blend(pass);
    pass.texture = textures[map];
    draw_menu_quad(renderer, rectangle, full, pass);
  };
  draw_map(platform::kMenuGpuAttenuate, [](platform::DrawState& pass) { pass.multiply = true; });
  draw_map(platform::kMenuGpuBoost, [](platform::DrawState& pass) { pass.brighten = true; });
  draw_map(platform::kMenuGpuBoostHigh, [](platform::DrawState& pass) { pass.brighten = true; });
  draw_map(platform::kMenuGpuAdd, [](platform::DrawState& pass) { pass.additive = true; });
  draw_map(platform::kMenuGpuSubtract, [](platform::DrawState& pass) { pass.subtract = true; });
  draw_map(platform::kMenuGpuOverlay, [](platform::DrawState&) {});
  renderer.end_scene();
}

bool SdlScreen2D::prepare_menu_gpu(const uint16_t* pixels, int width, int height, int pitch,
                                  bool rgb565, bool* cache_hit) {
  if (!menu_use_gpu_ || !menu_gpu_available_ || menu_hd_texture_ < 0) return false;
  try {
      if (!menu_gpu_composer_.prepare_gpu(*menu_background_, zrndr::menu_background_source(),
                                          zrndr::menu_background_blits(), pixels, width, height,
                                          pitch, rgb565, &menu_gpu_layers_, cache_hit))
          return false;
      if (menu_gpu_layers_.status != platform::MenuBackgroundGpuStatus::kReady)
          return false;
      // Only a map whose pass is needed gets a texture, and only a map whose pixels changed is
      // uploaded again: a scrolling menu usually changes the gain maps alone.
      bool created_texture = false;
      for (unsigned map = 0; map < platform::kMenuGpuMapCount; ++map) {
          if (!menu_gpu_layers_.used[map])
              continue;
          auto &texture = menu_gpu_textures_[map];
          const bool uploaded = menu_gpu_uploaded_revisions_[map] == menu_gpu_layers_.map_revisions[map];
          const auto action = platform::prepared_menu_texture_action(
              uploaded, texture >= 0, menu_gpu_width_, menu_gpu_height_, unsigned(width),
              unsigned(height));
          const auto *bytes = reinterpret_cast<const uint8_t *>(menu_gpu_layers_.maps[map].data());
          if (action == platform::PreparedMenuTextureAction::kCreate) {
              created_texture = true;
              if (texture >= 0)
                  render_->release_texture(texture);
              texture = -1;
              texture = render_->create_texture(width, height, bytes, 1);
              if (texture < 0) {
                  menu_gpu_available_ = false;
                  return false;
              }
          } else if (action == platform::PreparedMenuTextureAction::kUpdate) {
              render_->update_texture(texture, width, height, bytes);
          }
          menu_gpu_uploaded_revisions_[map] = menu_gpu_layers_.map_revisions[map];
      }
      // A texture made at an older frame size cannot be reused after a resize, even by a map
      // that is unused now: drop it so a later frame that needs it makes it again.
      for (unsigned map = 0; map < platform::kMenuGpuMapCount; ++map) {
          auto &texture = menu_gpu_textures_[map];
          if (!menu_gpu_layers_.used[map] && texture >= 0 &&
              (menu_gpu_width_ != width || menu_gpu_height_ != height)) {
              render_->release_texture(texture);
              texture = -1;
              menu_gpu_uploaded_revisions_[map] = 0;
          }
      }
      if (created_texture) {
          std::vector<int32_t> textures{menu_hd_texture_};
          for (int32_t texture : menu_gpu_textures_)
              if (texture >= 0)
                  textures.push_back(texture);
          render_->prepare_canvas_textures(textures);
      }
      menu_gpu_width_ = width;
      menu_gpu_height_ = height;
      return true;
  } catch (...) {
      menu_gpu_available_ = false;
      return false;
  }
}

void SdlScreen2D::draw_layer(int width, int height, bool blend, bool sharp,
                            const platform::MenuBackgroundLayerRect* rectangle) {
  platform::DrawState s;
  s.texture = texture_, s.address_u = s.address_v = 3;
  s.depth_write = false, s.depth_always = true, s.blend = blend, s.sharp = sharp;
  const auto rect = rectangle ? *rectangle : platform::menu_background_layer_rect(width, height);
  if (rectangle) {
    s.sharp = true;  // Canvas admission also works in strict GPU geometry mode.
    s.filter = platform::TextureFilter::kLinear;
  }
  render_->begin_canvas_scene();
  draw_menu_quad(*render_, rect, {0, 0, 1, 1}, s);
  render_->end_scene();
}

// Ours (#559, docs/fmv.md section 9): the HD movie frame drawn over the whole
// window at its own resolution (never through the 16-bit buffer), its rows
// kept in the shape the 16-bit movies have on a wide screen (movie_frame_fit).
// A canvas scope with an unfitted shape makes the renderer's scene the whole
// window (FrameRenderer sizes it by fit_rect), so the quad is in window pixels.
bool SdlScreen2D::present_frame_rgba(const uint8_t* rgba, int width, int height, int pitch, uint64_t serial,
                                     int src_top, int src_bottom) {
  // create_texture and update_texture take packed rows, which the decoder
  // gives (hd_movie_mf.cpp), so the frame is uploaded as it is, uncopied.
  const bool packed_rows = pitch == width * 4;
  if (!render_ || !rgba || width <= 0 || height <= 0 || !packed_rows) return false;
  FloatScope float_scope;  // the renderer's calls leave the game's floating point as it was
  if (serial != movie_serial_ || movie_texture_ < 0) {
    if (movie_texture_ >= 0 && (movie_texture_w_ != width || movie_texture_h_ != height)) release_frame_rgba();
    if (movie_texture_ < 0) {
      movie_texture_ = render_->create_texture(width, height, rgba, 1);
      movie_texture_w_ = width, movie_texture_h_ = height;
    } else {
      render_->update_texture(movie_texture_, width, height, rgba);
    }
    if (movie_texture_ < 0) return false;
    movie_serial_ = serial;
  }
  int window_width = width, window_height = height;
  if (hud_window_) SDL_GetWindowSizeInPixels(hud_window_, &window_width, &window_height);
  window_width = std::max(1, window_width);  // a minimized window may report 0
  window_height = std::max(1, window_height);
  const FitRect fit = movie_frame_fit(float(window_width), float(window_height), width, height, src_top, src_bottom);
  const bool has_rows = src_top >= 0 && src_bottom >= src_top && src_bottom < height;
  const platform::MenuBackgroundUvRect uv =
      has_rows ? platform::MenuBackgroundUvRect{0, float(src_top) / height, 1, float(src_bottom + 1) / height}
               : platform::MenuBackgroundUvRect{0, 0, 1, 1};
  platform::DrawState state;
  state.texture = movie_texture_;
  state.depth_write = false;
  state.depth_always = state.sharp = true;
  state.filter = platform::TextureFilter::kLinear;
  int vx, vy, vw, vh;
  render_->viewport(&vx, &vy, &vw, &vh);
  render_->flush();
  {
    MenuCanvasScope canvas(*render_, hud_shape_, true);
    render_->set_viewport(0, 0, window_width, window_height);
    render_->clear(true, 0, 0, 0);
    render_->begin_canvas_scene();
    draw_menu_quad(*render_, {fit.x, fit.y, fit.w, fit.h}, uv, state);
    render_->end_scene();
    render_->present();
    canvas.finish();
  }
  render_->set_viewport(vx, vy, vw, vh);
  ++frames;
  return true;
}

void SdlScreen2D::release_frame_rgba() {
  if (movie_texture_ >= 0 && render_) render_->release_texture(movie_texture_);
  movie_texture_ = -1;
  movie_texture_w_ = movie_texture_h_ = 0;
  movie_serial_ = 0;
}

void SdlScreen2D::present_16(const uint16_t* pixels, int width, int height, int pitch, bool rgb565) {
  if (menu_gpu_recording_) cancel_menu_observation();
  const bool sealed_menu = menu_gpu_sealed_;
  menu_gpu_sealed_ = false;
  auto cleanup_sealed = [&]() {
    if (sealed_menu && hud_ && hud_->menu_sealed()) hud_->cancel();
  };
  if (!render_ || width <= 0 || height <= 0) {
    cleanup_sealed();
    return;
  }
  FloatScope float_scope;
  // Invalid native strides cannot be read safely even for fallback presentation.
  if (!pixels || pitch < int64_t(width) * 2 || pitch % 2 != 0) {
      cleanup_sealed();
      log_native_menu_fallback();
      return;
  }
  ++frames;
  bool menu_background_shown = false;
  bool gpu_shown = false, cache_hit = false;
  bool live_replay_shown = false;
  bool live_hd_background_quad = false;
  platform::MenuBackgroundUvRect live_bg_uv{};
  int window_width = width, window_height = height;
  if (hud_window_) SDL_GetWindowSizeInPixels(hud_window_, &window_width, &window_height);
  // Minimized windows may report zero. Keep a valid logical canvas until the
  // backend can present again; no window-sized storage is allocated here.
  window_width = std::max(1, window_width);
  window_height = std::max(1, window_height);
  const auto menu_start = std::chrono::steady_clock::now();
  const bool have_menu = menu_background_ && zrndr::menu_background_source() &&
                         !zrndr::menu_background_blits().empty();
  const char* reason = "requested-cpu";
  // What the background is drawn at: the GPU path samples the HD image straight into the
  // window; the CPU path composes a texture at the frame's fit inside the window (capped at
  // 1080 high) and stretches it over the fitted rectangle.
  int background_width = window_width, background_height = window_height;
  const bool recorded_live_frame =
      live_menu_gpu_enabled() && pixels == menu_gpu_target_ &&
      width == menu_gpu_recorded_width_ && height == menu_gpu_recorded_height_ &&
      pitch == menu_gpu_recorded_pitch_;

  const bool can_try_live_replay =
      sealed_menu && hud_ && hud_->menu_sealed() && rgb565 && recorded_live_frame;
  if (can_try_live_replay) {
    // Menu screens redraw onto a persistent canvas without clearing. Only replay a
    // recorded draw list when this frame itself redrew complete opaque background
    // coverage before any foreground element; partial redraws fall back to the
    // complete current CPU shadow so untouched regions are never blank or stale.
    const auto& bg_blits = zrndr::menu_background_blits();
    const bool current_frame_bg =
        hud_->menu_background_skipped() > 0 &&
        bg_blits.size() == hud_->menu_background_skipped();
    const bool background_ok =
        menu_background_ != nullptr && menu_use_gpu_ && menu_gpu_available_ &&
        menu_hd_texture_ >= 0 && current_frame_bg &&
        validate_live_menu_background_uv(
            *menu_background_, zrndr::menu_background_source(), bg_blits, width, height,
            menu_hd_bound_width_, menu_hd_bound_height_, &live_bg_uv);
    if (background_ok) {
      live_hd_background_quad = true;
    }
    if (background_ok) {
      try {
        std::vector<int32_t> preflight_textures;
        if (live_hd_background_quad && menu_hd_texture_ >= 0) {
          preflight_textures.push_back(menu_hd_texture_);
        }
        hud_->collect_menu_textures(&preflight_textures);
        if (!preflight_textures.empty()) {
          render_->prepare_canvas_textures(preflight_textures);
        }
        if (hud_->has_menu_ripples())
            render_->prepare_menu_ripple();
        live_replay_shown = true;
        if (live_hd_background_quad) {
          gpu_shown = true;
          menu_background_shown = true;
          cache_hit = true;
        }
      } catch (...) {
        hud_->record_menu_preflight_failure();
        if (live_hd_background_quad) {
          menu_gpu_available_ = false;
          live_hd_background_quad = false;
        }
        live_replay_shown = false;
      }
    } else {
      hud_->cancel();
    }
  } else {
    cleanup_sealed();
  }

  // A rejected draw list may contain writes that the legacy background classifier cannot
  // reconstruct. Present its complete current shadow instead of inferring those writes again.
  // A frame that was never recorded (for example one presented before the engine armed
  // recording, or by a host that does not record) keeps the Stage C background.
  if (!live_replay_shown && have_menu && !recorded_live_frame) {
    if (!can_try_live_replay) {
      gpu_shown = prepare_menu_gpu(pixels, width, height, pitch, rgb565, &cache_hit);
      menu_background_shown = gpu_shown;
    }
    if (!gpu_shown) {
      if (menu_use_gpu_) {
        if (menu_hd_texture_ < 0)
          reason = "gpu-texture-unavailable";
        else if (!menu_gpu_available_)
          reason = "gpu-layer-unavailable";
        else if (can_try_live_replay)
          reason = "live-menu-fallback";
        else
          reason = platform::menu_background_gpu_status_name(menu_gpu_layers_.status);
        // Logged once per process so a log shows that the slower CPU compositor
        // took over, and why, without printing a line every menu frame.
        static bool fallback_logged = false;
        if (!fallback_logged) {
          fallback_logged = true;
          std::fprintf(stderr, "mw3: menu background GPU path unavailable (%s), using the CPU compositor\n",
                       reason);
        }
      }
      try {
          const auto output = platform::menu_background_output_size(width, height, window_width,
                                                                    window_height, 1080);
          const unsigned output_width = output.width, output_height = output.height;
          background_width = int(output_width), background_height = int(output_height);
          if (menu_composer_.compose(*menu_background_, zrndr::menu_background_source(),
                                     zrndr::menu_background_blits(), pixels, width, height, pitch,
                                     rgb565, output_width, output_height, &menu_composed_,
                                     &cache_hit)) {
              const auto *composed_bytes = reinterpret_cast<const uint8_t *>(menu_composed_.data());
              const auto texture_action = platform::prepared_menu_texture_action(
                  cache_hit, texture_ >= 0, tw_, th_, output_width, output_height);
              if (texture_action != platform::PreparedMenuTextureAction::kReuse)
                  native_texture_current_ = false;
              if (texture_action == platform::PreparedMenuTextureAction::kCreate) {
                  if (texture_ >= 0)
                      render_->release_texture(texture_);
                  texture_ = -1;
                  texture_ = render_->create_texture(int(output_width), int(output_height),
                                                     composed_bytes, 1);
                  if (texture_ < 0)
                      throw std::runtime_error("Menu HD background texture allocation failed");
                  tw_ = int(output_width), th_ = int(output_height);
              } else if (texture_action == platform::PreparedMenuTextureAction::kUpdate) {
                  render_->update_texture(texture_, int(output_width), int(output_height),
                                          composed_bytes);
              }
              if (texture_action != platform::PreparedMenuTextureAction::kReuse) {
                  // The Vulkan renderer only stores the pixels here; the image is allocated at the
                  // frame's flush, outside this try. Allocate it now so a failure falls back to
                  // the native frame instead of escaping into the render worker.
                  render_->prepare_canvas_textures({texture_});
              }
              menu_background_shown = true;
          }
      } catch (...) {
          menu_composer_.invalidate_cache();
          // The texture may be half made: drop it so the native frame path builds its own.
          if (texture_ >= 0)
              render_->release_texture(texture_);
          texture_ = -1;
          tw_ = th_ = 0;
      }
      if (!menu_background_shown)
          log_native_menu_fallback();
    }
  }
  if (!live_replay_shown && !menu_background_shown) {
    menu_composer_.invalidate_cache();
    menu_gpu_composer_.invalidate_cache();
    upload(pixels, width, height, pitch, rgb565, false, 0);
  }
  // FIX (B), playtest W22: the 3D's viewport back after the layer. On a canvas
  // (16:9 past mode 10) the menus' 853x480 left on it made the mission after
  // the pause draw the frame's top-left corner over the whole window.
  int vx = 0, vy = 0, vw = 640, vh = 480;  // unknown: the frame's
  render_->viewport(&vx, &vy, &vw, &vh);
  render_->flush();
  const bool use_menu_layout = menu_layout_active_ && live_menu_gpu_enabled();
  set_menu_layout_active(use_menu_layout);
  const bool use_explicit_menu_canvas =
      menu_background_shown || live_replay_shown || use_menu_layout;
  const bool frontend_menu_canvas = !(in_mission && in_mission());
  MenuCanvasScope canvas(*render_, hud_shape_, use_explicit_menu_canvas, frontend_menu_canvas);
  render_->set_viewport(0, 0, width, height);
  render_->clear(true, 0, 0, 0);
  auto cover = platform::menu_background_cover_rect(width, height, window_width, window_height);
  const FrameShape base_shape = hud_shape_ ? *hud_shape_ : FrameShape{};
  const FitRect fit = use_menu_layout
                          ? menu_fit_rect(float(window_width), float(window_height), base_shape,
                                          width, height)
                          : fit_rect(float(window_width), float(window_height), base_shape);
  const platform::MenuBackgroundLayerRect fitted{
      fit.x * width / window_width, fit.y * height / window_height,
      fit.w * width / window_width, fit.h * height / window_height};
  // Geometry is expressed in the original logical viewport, while the
  // cover calculation is in output pixels. This keeps the scale uniform.
  cover.x *= float(width) / window_width;
  cover.width *= float(width) / window_width;
  cover.y *= float(height) / window_height;
  cover.height *= float(height) / window_height;
  if (live_replay_shown) {
    render_->begin_canvas_scene();
    if (live_hd_background_quad) {
      platform::DrawState bg_state;
      bg_state.depth_write = false;
      bg_state.depth_always = bg_state.sharp = true;
      bg_state.texture = menu_hd_texture_;
      bg_state.filter = platform::TextureFilter::kLinear;
      const auto background_uv = platform::menu_background_extend_uv(live_bg_uv, fitted, cover);
      draw_menu_quad(*render_, cover, background_uv, bg_state);
    }
    hud_->submit_menu(&fitted, false);
    render_->end_scene();
  } else if (gpu_shown)
    draw_menu_background_gpu(*render_, menu_hd_texture_, menu_gpu_textures_, menu_gpu_layers_, fitted, &cover);
  else {
      // Both requested CPU mode and GPU fallback retain the same cleared surround.
      // When the live menu feature is active, native fallback also draws into `fitted`
      // under MenuCanvasScope so presentation and input share one menu canvas rectangle.
      draw_layer(width, height, false, !menu_background_shown,
                 (menu_background_shown || use_menu_layout) ? &fitted : nullptr);
  }
  if (have_menu) {
    const auto now = std::chrono::steady_clock::now();
    const double milliseconds = std::chrono::duration<double, std::milli>(now - menu_start).count();
    menu_background_report_milliseconds_ += milliseconds;
    if (gpu_shown) menu_background_report_gpu_milliseconds_ += milliseconds;
    ++menu_background_report_frames_;
    menu_background_report_hits_ += cache_hit;
    menu_background_report_gpu_frames_ += gpu_shown;
    if (std::chrono::duration<double>(now - menu_background_report_start_).count() >= 1.0) {
      const unsigned cpu_frames = menu_background_report_frames_ - menu_background_report_gpu_frames_;
      const double gpu_average = menu_background_report_gpu_frames_ == 0 ? 0 :
          menu_background_report_gpu_milliseconds_ / menu_background_report_gpu_frames_;
      const double cpu_average = cpu_frames == 0 ? 0 :
          (menu_background_report_milliseconds_ - menu_background_report_gpu_milliseconds_) / cpu_frames;
      std::fprintf(stderr,
          "mw3: menu background path=%s reason=%s CPU prepare/upload/submit "
          "gpu=%.3f ms/frame (%u) cpu=%.3f ms/frame (%u), output=%dx%d window=%dx%d "
          "maps=%dx%d cache=%u/%u\n",
          gpu_shown ? "gpu" : "cpu", gpu_shown ? "ready" : reason,
          gpu_average, menu_background_report_gpu_frames_, cpu_average, cpu_frames,
          background_width, background_height, window_width, window_height, width, height,
          menu_background_report_hits_, menu_background_report_frames_);
      menu_background_report_start_ = now;
      menu_background_report_frames_ = menu_background_report_hits_ = menu_background_report_gpu_frames_ = 0;
      menu_background_report_milliseconds_ = 0;
      menu_background_report_gpu_milliseconds_ = 0;
    }
  }
  render_->present();
  render_->set_viewport(vx, vy, vw, vh);
  canvas.finish();
}

// Ours (#552): constructors can run before the new menu becomes the app's current state.
// Share the configuration gate, while recording/presentation still reject active Core gameplay.
bool SdlScreen2D::menu_gpu_configured() const {
  if (!render_ || !hud_ || !menu_use_gpu_ || menu_observation_enabled_) return false;
  return mw3_menu_gpu_env() == 1;
}

bool SdlScreen2D::live_menu_gpu_enabled() const {
  if (!menu_gpu_configured()) return false;
  // The engine arms menu recording for every canvas, mission modes included. Gating here keeps
  // recording, the menu layout and present_16's menu canvas off for the whole mission.
  const bool mission_running = in_mission && in_mission();
  return !mission_running;
}

// Ours (#552): the decision precedes the first menu frame, so use the presenter's readiness,
// not last frame's blits. Live GPU frames need the uploaded HD texture. Disabling live replay
// (or selecting CPU composition) still permits Stage C's HD compositor in present_16.
bool SdlScreen2D::hd_menu_background_ready() const {
  if (!render_ || !menu_background_) return false;
  if (!menu_gpu_configured()) return true;
  return menu_gpu_available_ && menu_hd_texture_ >= 0;
}

std::shared_ptr<const platform::HudImage> cover_crop_menu_background(
    const platform::MenuBackgroundImage& background, int width, int height) {
  if (width <= 0 || height <= 0 || background.width == 0 || background.height == 0) return {};
  const size_t expected_rgb = size_t(background.width) * background.height * 3;
  if (background.rgb.size() != expected_rgb) return {};
  FloatScope float_scope;
  const int src_w = static_cast<int>(background.width);
  const int src_h = static_cast<int>(background.height);
  int crop_w = src_w, crop_h = src_h;
  if (int64_t(src_w) * height > int64_t(src_h) * width) {
    crop_w = std::max(1, static_cast<int>(int64_t(src_h) * width / height));
  } else if (int64_t(src_w) * height < int64_t(src_h) * width) {
    crop_h = std::max(1, static_cast<int>(int64_t(src_w) * height / width));
  }
  const int crop_x = (src_w - crop_w) / 2;
  const int crop_y = (src_h - crop_h) / 2;
  constexpr int kMaxSide = 1024;
  int out_w = crop_w, out_h = crop_h;
  if (out_w > kMaxSide || out_h > kMaxSide) {
    if (out_w >= out_h) {
      out_w = kMaxSide;
      out_h = std::clamp(static_cast<int>(std::lround(double(crop_h) * kMaxSide / double(crop_w))),
                         1, kMaxSide);
    } else {
      out_h = kMaxSide;
      out_w = std::clamp(static_cast<int>(std::lround(double(crop_w) * kMaxSide / double(crop_h))),
                         1, kMaxSide);
    }
  }
  auto out = std::make_shared<platform::HudImage>();
  out->width = static_cast<uint32_t>(out_w);
  out->height = static_cast<uint32_t>(out_h);
  out->pixels.resize(size_t(out_w) * out_h);
  const double scale_x = double(crop_w) / double(out_w);
  const double scale_y = double(crop_h) / double(out_h);
  for (int oy = 0; oy < out_h; ++oy) {
    const double fy0 = double(crop_y) + double(oy) * scale_y;
    const double fy1 = double(crop_y) + double(oy + 1) * scale_y;
    const int sy0 = std::clamp(static_cast<int>(std::floor(fy0)), 0, src_h - 1);
    const int sy1 = std::clamp(static_cast<int>(std::ceil(fy1)) - 1, sy0, src_h - 1);
    for (int ox = 0; ox < out_w; ++ox) {
      const double fx0 = double(crop_x) + double(ox) * scale_x;
      const double fx1 = double(crop_x) + double(ox + 1) * scale_x;
      const int sx0 = std::clamp(static_cast<int>(std::floor(fx0)), 0, src_w - 1);
      const int sx1 = std::clamp(static_cast<int>(std::ceil(fx1)) - 1, sx0, src_w - 1);
      double r = 0.0, g = 0.0, b = 0.0, weight = 0.0;
      for (int sy = sy0; sy <= sy1; ++sy) {
        const double wy = std::min(fy1, double(sy + 1)) - std::max(fy0, double(sy));
        if (wy <= 0.0) continue;
        const size_t row_off = size_t(sy) * src_w;
        for (int sx = sx0; sx <= sx1; ++sx) {
          const double wx = std::min(fx1, double(sx + 1)) - std::max(fx0, double(sx));
          if (wx <= 0.0) continue;
          const double w = wx * wy;
          const size_t at = (row_off + sx) * 3;
          r += w * background.rgb[at];
          g += w * background.rgb[at + 1];
          b += w * background.rgb[at + 2];
          weight += w;
        }
      }
      const uint32_t cr = weight > 0.0 ? static_cast<uint32_t>(std::clamp(std::lround(r / weight), 0L, 255L)) : 0u;
      const uint32_t cg = weight > 0.0 ? static_cast<uint32_t>(std::clamp(std::lround(g / weight), 0L, 255L)) : 0u;
      const uint32_t cb = weight > 0.0 ? static_cast<uint32_t>(std::clamp(std::lround(b / weight), 0L, 255L)) : 0u;
      out->pixels[size_t(oy) * out_w + ox] = 0xff000000u | cr | (cg << 8) | (cb << 16);
    }
  }
  return out;
}

void SdlScreen2D::set_transient_menu_artwork(uint64_t identity,
                                             std::shared_ptr<const platform::HudImage> image) {
  if (!hud_) return;
  try {
    hud_->set_transient_menu_artwork(identity, std::move(image));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "mw3: transient menu artwork rejected: %s\n", error.what());
  } catch (...) {
    std::fprintf(stderr, "mw3: transient menu artwork rejected\n");
  }
}

void SdlScreen2D::clear_transient_menu_artwork() {
  if (hud_) hud_->clear_transient_menu_artwork();
}

std::shared_ptr<const platform::HudImage> SdlScreen2D::hd_menu_background_crop(int width, int height) const {
  if (!menu_background_) return {};
  return cover_crop_menu_background(*menu_background_, width, height);
}

void SdlScreen2D::set_menu_layout_active(bool active) noexcept {
  menu_layout_active_ = active;
  if (hud_shape_) hud_shape_->menu_layout_active = active;
}

SdlScreen2D::SdlScreen2D(FrameRenderer* render, const HudOptions& options, SDL_Window* window,
                         const FrameShape* shape, const HudArtworkSelection& hud_selection)
    : render_(render), hud_window_(window), hud_shape_(shape) {
  menu_observation_enabled_ = options.observe_menu;
  if (options.mode != "original" && options.mode != "core-critical")
    throw std::runtime_error("--cc-hud supports original or core-critical");
  if (options.menu_background_renderer != "cpu" && options.menu_background_renderer != "gpu")
    throw std::runtime_error("--cc-menu-background-renderer supports cpu or gpu");
  menu_use_gpu_ = options.menu_background_renderer == "gpu";
  hud_overlay_enabled_ = options.mode == "core-critical";
  if (hud_overlay_enabled_ || (render_ && (menu_observation_enabled_ || menu_use_gpu_))) {
    if (!render_) throw std::runtime_error("Core Critical HUD requires a renderer");
    HudOptions hud_options = options;
    hud_options.mode = "core-critical";
    if (!hud_overlay_enabled_) {
      hud_options.text = false;
      hud_options.artwork.clear();
    }
    hud_ = std::make_unique<GpuHud>(
        *render_, hud_options, hud_overlay_enabled_ ? hud_selection : HudArtworkSelection{});
  }
  if (!options.menu_background.empty()) {
    if (!render_) throw std::runtime_error("Menu HD background requires a renderer");
    menu_background_ = std::make_unique<platform::MenuBackgroundImage>(
        platform::load_menu_background(options.menu_background));
    if (menu_use_gpu_) {
        try {
            // create_texture/update_texture expose no mip levels. Area-filter once
            // near the displayed size instead: a 480-high menu views half a 960-high
            // source canvas. Retain the full image for CPU composition and UV centres.
            int window_width = 0, window_height = 0;
            if (hud_window_)
                SDL_GetWindowSizeInPixels(hud_window_, &window_width, &window_height);
            int display_height = 0;
            if (window_height <= 0) {
                // Minimised or not yet sized: ask the display instead of capping the texture.
                const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
                if (mode) display_height = mode->h;
            }
            const auto image = platform::menu_background_upload_image(
                *menu_background_, platform::menu_background_upload_height(
                                       window_height, display_height, menu_background_->height));
            // The GPU samples this filtered copy: the half texel in the UVs is its, not the full
            // image's.
            menu_hd_bound_width_ = image.width;
            menu_hd_bound_height_ = image.height;
            menu_gpu_composer_.set_bound_texture_size(image.width, image.height);
            std::vector<uint32_t> rgba(size_t(image.width) * image.height);
            for (size_t at = 0; at < rgba.size(); ++at)
                rgba[at] = 0xff000000u | uint32_t(image.rgb[at * 3]) |
                           uint32_t(image.rgb[at * 3 + 1]) << 8 |
                           uint32_t(image.rgb[at * 3 + 2]) << 16;
            menu_hd_texture_ =
                render_->create_texture(int(image.width), int(image.height),
                                        reinterpret_cast<const uint8_t *>(rgba.data()), 1);
            if (menu_hd_texture_ < 0)
                menu_gpu_available_ = false;
        } catch (...) {
            menu_gpu_available_ = false;
        }
    }
  }
}
SdlScreen2D::~SdlScreen2D() {
  set_menu_layout_active(false);
  cancel_menu_observation();
  if (!render_) return;
  for (int32_t texture : menu_gpu_textures_)
    if (texture >= 0) render_->release_texture(texture);
  if (menu_hd_texture_ >= 0) render_->release_texture(menu_hd_texture_);
  if (texture_ >= 0) render_->release_texture(texture_);
  release_frame_rgba();
}
void SdlScreen2D::begin_overlay_16(const uint16_t* target, int width, int height, int pitch) {
  set_menu_layout_active(false);
  cancel_menu_observation();
  if (!hud_overlay_enabled_ || !hud_) return;
  int output_height = height;
  if (hud_window_) {
    int output_width = 0;
    SDL_GetWindowSizeInPixels(hud_window_, &output_width, &output_height);
    if (hud_shape_ && hud_shape_->fit && hud_shape_->frame_w > 0)
      output_height = std::min(output_height, int(int64_t(output_width) * hud_shape_->frame_h / hud_shape_->frame_w));
  }
  hud_->begin(target, width, height, pitch, output_height);
}
void SdlScreen2D::cancel_overlay_16() {
  set_menu_layout_active(false);
  cancel_menu_observation();
  if (hud_) hud_->cancel();
}
void SdlScreen2D::begin_menu_observation(const uint16_t* target, int width, int height, int pitch) {
  cancel_menu_observation();
  const bool live_enabled = live_menu_gpu_enabled();
  set_menu_layout_active(live_enabled);
  if (!hud_) return;
  int output_width = width, output_height = height;
  if (hud_window_) {
    SDL_GetWindowSizeInPixels(hud_window_, &output_width, &output_height);
    const FrameShape base_shape = hud_shape_ ? *hud_shape_ : FrameShape{};
    const FitRect fit = live_enabled
                            ? menu_fit_rect(float(output_width), float(output_height), base_shape,
                                            width, height)
                            : fit_rect(float(output_width), float(output_height), base_shape);
    if (fit.h > 0) output_height = int(std::lround(fit.h));
  }
  if (menu_observation_enabled_) {
    // A false result means another target owns the draw observer or this target is unusable:
    // skip observing this frame rather than throwing out of the engine's frame clear.
    if (!hud_->begin_observation(target, width, height, pitch, output_height)) return;
    menu_observation_active_ = true;
    if (menu_report_start_ == std::chrono::steady_clock::time_point{})
      menu_report_start_ = std::chrono::steady_clock::now();
    return;
  }
  if (!live_enabled) return;
  const bool skip_bg =
      menu_background_ != nullptr && menu_use_gpu_ && menu_gpu_available_ && menu_hd_texture_ >= 0;
  if (!hud_->begin_menu(target, width, height, pitch, output_height, skip_bg)) return;
  // HD menu stage D: draw menu text and sprites at the scale the 4:3 menu is shown at, so they
  // are rasterised for the output instead of being upscaled with the native canvas.
  hud_->set_menu_presentation(menu_presentation_scale(width, height, output_width, output_height));
  menu_gpu_recording_ = true;
  menu_gpu_sealed_ = false;
  menu_gpu_target_ = target;
  menu_gpu_recorded_width_ = width;
  menu_gpu_recorded_height_ = height;
  menu_gpu_recorded_pitch_ = pitch;
}
void SdlScreen2D::cancel_menu_observation() noexcept {
  const bool was_active = menu_observation_active_ || menu_gpu_recording_ || menu_gpu_sealed_;
  // The engine also calls this after a successful flip. Input between frames must keep
  // matching the menu still visible; only abandoning an unfinished frame resets its policy.
  if (was_active) set_menu_layout_active(false);
  menu_observation_active_ = false;
  menu_gpu_recording_ = false;
  menu_gpu_sealed_ = false;
  menu_gpu_target_ = nullptr;
  menu_gpu_recorded_width_ = menu_gpu_recorded_height_ = menu_gpu_recorded_pitch_ = 0;
  if (was_active && hud_) hud_->cancel();
}
void SdlScreen2D::finish_menu_observation() noexcept {
  if (menu_gpu_recording_) {
    menu_gpu_recording_ = false;
    try {
      menu_gpu_sealed_ = hud_ && hud_->seal_menu();
    } catch (const std::exception& error) {
      menu_gpu_sealed_ = false;
      if (hud_) hud_->cancel();
      std::fprintf(stderr, "mw3: live menu GPU seal failed; using fallback presentation: %s\n",
                   error.what());
    } catch (...) {
      menu_gpu_sealed_ = false;
      if (hud_) hud_->cancel();
      std::fprintf(stderr, "mw3: live menu GPU seal failed; using fallback presentation\n");
    }
    return;
  }
  if (!menu_observation_active_) return;
  menu_observation_active_ = false;
  bool observer_failed = false;
  try {
    if (hud_) hud_->finish();
  } catch (const std::exception& error) {
    observer_failed = true;
    if (hud_) hud_->cancel();
    std::fprintf(stderr, "mw3: menu observer failed; using native presentation: %s\n", error.what());
  } catch (...) {
    observer_failed = true;
    if (hud_) hud_->cancel();
    std::fprintf(stderr, "mw3: menu observer failed; using native presentation\n");
  }
  if (!hud_) return;
  try {
    ++menu_report_frames_;
    menu_report_images_ += hud_->frame_stats().images;
    menu_report_text_hits_ += hud_->frame_stats().text_hits;
    for (const auto& [reason, count] : hud_->frame_stats().shadow_reasons)
      menu_report_shadow_reasons_[reason] += count;
    // An empty frame is not a fallback; only a failure or a recorded shadow reason is.
    menu_report_fallbacks_ += observer_failed || hud_->frame_stats().fallback;
    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration<double>(now - menu_report_start_).count() < 1.0 ||
        menu_report_frames_ == 0)
      return;
    std::fprintf(stderr,
                 "mw3: menu observer %llu frames, %llu images, %llu text hits, %llu fallbacks\n",
                 static_cast<unsigned long long>(menu_report_frames_),
                 static_cast<unsigned long long>(menu_report_images_),
                 static_cast<unsigned long long>(menu_report_text_hits_),
                 static_cast<unsigned long long>(menu_report_fallbacks_));
    for (const auto& [reason, count] : menu_report_shadow_reasons_)
      std::fprintf(stderr, "mw3: menu observer fallback %s: %llu\n", reason.c_str(),
                   static_cast<unsigned long long>(count));
    menu_report_start_ = now;
    menu_report_frames_ = menu_report_images_ = menu_report_text_hits_ = menu_report_fallbacks_ = 0;
    menu_report_shadow_reasons_.clear();
  } catch (...) {
    std::fprintf(stderr, "mw3: menu observer counters could not be recorded\n");
  }
}
void SdlScreen2D::overlay_16(const uint16_t* pixels, int width, int height, int pitch, bool rgb565, uint16_t key,
                             const uint8_t* alpha, const uint16_t* colour) {
  if (!render_ || width <= 0 || height <= 0) return;
  if (hud_overlay_enabled_ && hud_ && hud_->finish()) return;
  render_->flush();
  // Nothing drawn (every pixel still the key): nothing to lay over the frame.
  // A frame's locks often draw nothing (performance.md); the conversion,
  // upload and draw of the whole layer are skipped.
  if (layer_empty(pixels, width, height, pitch, key)) return;
  upload(pixels, width, height, pitch, rgb565, true, key, alpha, colour);
  int vx = 0, vy = 0, vw = 640, vh = 480;  // unknown: the frame's
  render_->viewport(&vx, &vy, &vw, &vh);
  render_->set_viewport(0, 0, width, height);
  draw_layer(width, height, true);
  render_->set_viewport(vx, vy, vw, vh);
}

void SdlAlert::abort_message(const std::string& message) {
  std::fprintf(stderr, "mw3: %s\n", message.c_str());
  if (!headless_) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 3", message.c_str(), parent_);
}

int32_t SdlAlert::message_box(const std::string& text, const std::string& caption, uint32_t style) {
  // W16 (upgrades/game_boxes.h): the game's own box while its screens are up (it logs the words, W11); this
  // system box only before.
  if (!headless_ && mech3::game_box()) return mech3::game_box()(text, caption, style);
  std::fprintf(stderr, "mw3: [%s] %s\n", caption.c_str(), text.c_str());
  if (headless_) return 1;
  const bool ok_cancel = (style & 0xf) == 1;
  SDL_MessageBoxButtonData buttons[2] = {
      {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "OK"},
      {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 2, "Cancel"}};
  SDL_MessageBoxData box{};
  box.flags = (style & 0xf0) == 0x10 ? SDL_MESSAGEBOX_ERROR : (style & 0xf0) == 0x30 ? SDL_MESSAGEBOX_WARNING
                                                                                     : SDL_MESSAGEBOX_INFORMATION;
  box.window = parent_;
  box.title = caption.c_str();
  box.message = text.c_str();
  box.numbuttons = ok_cancel ? 2 : 1;
  box.buttons = buttons;
  int hit = 1;
  if (!SDL_ShowMessageBox(&box, &hit)) return 1;
  return hit == 2 ? 2 : 1;  // IDOK / IDCANCEL
}

Uint32 SdlPump::music_event() {
  static const Uint32 e = SDL_RegisterEvents(1);
  return e;
}

bool SdlPump::peek() {
  // Only a pass that runs the game (no message waiting: the loop's idle
  // branch) is one of --frame-ms's steps. A pass that only takes a window
  // or SDL event counted too once, and as those come with the host's timing,
  // the game's clock (and a seeded run) differed with the machine's load.
  SDL_PumpEvents();
  const bool waiting = !quit_ && SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0;
  if (each_pass && !waiting) each_pass();
  if (photo_idle && !waiting) photo_idle();  // Ours (#781): no callback on excluded launches.
  if (!quit_ && should_quit && should_quit()) post_quit();
  if (quit_) return true;
  return waiting;
}

bool SdlPump::pump() {
  SDL_Event e;
  if (!SDL_PollEvent(&e)) return !quit_;  // WM_QUIT is the last message
  handle(e);
  return !(quit_ && e.type == SDL_EVENT_QUIT);
}

void SdlPump::handle(const SDL_Event& e) {
  if (input_) input_->observe_photo_input(e);  // Ours (#781): physical release observation only.
  // Ours: Alt+Enter toggles fullscreen and a window. Neither key is the
  // game's then: the Enter would press a menu's default button.
  if ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) &&
      (e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER) &&
      (enter_swallowed_ || (e.type == SDL_EVENT_KEY_DOWN && (e.key.mod & SDL_KMOD_ALT)))) {
    enter_swallowed_ = e.type == SDL_EVENT_KEY_DOWN;
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && toggle_fullscreen) toggle_fullscreen();
    return;
  }
  const bool overlay_took = overlay_event && overlay_event(e);
  if (overlay_took) return;
  if (intercept && intercept(e)) return;
  if (input_) input_->on_event(e);
  switch (e.type) {
    case SDL_EVENT_QUIT:
      quit_ = true;
      break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:  // WM_CLOSE: the frame is destroyed, PostQuitMessage
      post_quit();
      break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      if (focus_changed) focus_changed(true);
      if (app_ && !app_->active() && !(hold_inactive && hold_inactive())) app_->on_window_activate(1);  // WA_ACTIVE
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      if (focus_changed) focus_changed(false);
      if (app_ && app_->active() && !stays_active) app_->on_window_activate(0);
      break;
    default:
      if (e.type == music_event() && app_) {
        const zsnd_cd::State& s = zsnd_cd::state();
        if (s.track + 1 < s.end_track && !zsnd_cd::track_path(s.track + 1).empty())
          zsnd_cd::on_output_finished();  // a CD plays on into the next track
        else
          app_->message(1, 0);  // MM_MCINOTIFY, MCI_NOTIFY_SUCCESSFUL (0x00590740)
      }
      break;
  }
}

void SdlPump::wait(uint32_t ms) { SDL_WaitEventTimeout(nullptr, static_cast<Sint32>(ms)); }

void SdlPump::post_quit() {
  if (quit_) return;
  quit_ = true;
  SDL_Event q{};
  q.type = SDL_EVENT_QUIT;
  SDL_PushEvent(&q);
}

void SdlPump::raise_priority() { SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH); }

}  // namespace sdlfe
