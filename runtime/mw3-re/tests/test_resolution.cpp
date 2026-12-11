// Any screen size and 16:9 (docs/resolution.md section 5): the modes' sizes,
// the device's range and RESOLUTION's list, and the camera's horizontal angle,
// with zfix's any_resolution on and off (off: the original's).
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "check.h"
#include "frontend/sdl/sdl_fit.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/window.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/ztwod/twod_host.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app_hooks.h"
#include "mech3/hud.h"
#include "mech3/options.h"
#include "mech3/options_menu.h"

namespace {

struct FixOn {
  bool was = zfix::options().any_resolution;
  explicit FixOn(bool on) { zfix::options().any_resolution = on; }
  ~FixOn() { zfix::options().any_resolution = was; }
};

// Restore options, hooks, host, projection, draw state, scene camera, and the
// captured producer view with its canvas/camera metadata after each test.
struct ResolutionStateGuard {
  mech3::Options options = mech3::options();
  zfix::Options fixes = zfix::options();
  mech3::OptionsHooks* options_hooks = &mech3::options_hooks();
  mech3::HudHooks* hud_hooks = &mech3::hud_hooks();
  ztwod::Host* host = &ztwod::host();
  zmth::Projection projection = zmth::projection();
  zmod::DrawState draw_state = zmod::draw_state();
  zcls::Camera* camera = zcls::scene_walk().camera;
  zvid::ProducerViewStateForTest producer_view =
      zvid::capture_producer_view_state_for_test();

  ~ResolutionStateGuard() {
    ztwod::set_host(host);
    mech3::set_hud_hooks(hud_hooks);
    mech3::set_options_hooks(options_hooks);
    mech3::options() = options;
    zfix::options() = fixes;
    zmod::draw_state() = draw_state;
    zmth::projection() = projection;
    zcls::scene_walk().camera = camera;
    zvid::restore_producer_view_for_test(producer_view);
  }
};

// A camera with plain angles in place of the engine's: what 0x004f3ee0 reads
// and 0x004f3d90 writes.
struct FovHooks : mech3::OptionsHooks {
  float h = 1.3962634f, v = 1.0471976f;
  int sets = 0;
  void camera_get_fov(mech3::Handle, float* x, float* y) override { *x = h, *y = v; }
  void camera_set_fov(mech3::Handle, float x, float y) override { h = x, v = y, ++sets; }
  uint32_t unported(const char*, std::initializer_list<zgame::Arg>) override { return 0; }
};

float camera_h_at(int32_t w, int32_t h, float vfov = 1.0471976f) {
  FovHooks hooks;
  hooks.v = vfov;
  mech3::OptionsHooks& old = mech3::options_hooks();
  mech3::set_options_hooks(&hooks);
  mech3::set_render_size(w, h);
  mech3::set_camera(1);
  mech3::set_camera(0);
  mech3::set_options_hooks(&old);
  return hooks.v == vfov ? hooks.h : -1.0f;
}

// The original's 0x0040d590, as test_app_options.py checks it.
float linear(int32_t w, int32_t h, float vfov) {
  return static_cast<float>(static_cast<double>(w) * vfov / static_cast<double>(h));
}

// Horizontal over vertical scale of the projection (render.md section 0).
double squeeze(float hfov, float vfov, int32_t w, int32_t h) {
  return (w / std::tan(hfov * 0.5)) / (h / std::tan(vfov * 0.5));
}

struct RangeEngine : mech3::Engine {
  int32_t total = 4 << 20, used = 0;
  int32_t video_memory_total() override { return total; }
  int32_t video_memory_used() override { return used; }
  const char* message(int32_t id) override {
    static std::string s;
    s = "msg" + std::to_string(id);
    return s.c_str();
  }
  uint32_t unported(const char*, std::initializer_list<zgame::Arg>) override { return 0; }
};

struct HudZoomProjectionHooks : mech3::HudHooks {
  std::vector<zcls::Node*> nodes;

  uint32_t keep(zcls::Node* node) {
    nodes.push_back(node);
    return static_cast<uint32_t>(nodes.size());
  }
  uint32_t world() override { return 1; }
  uint32_t world_node(uint32_t) override { return 0; }
  void player_camera_clip(float* near_z, float* far_z) override {
    *near_z = 1.0f;
    *far_z = 500.0f;
  }
  zcls::Node* node(uint32_t handle) const {
    return handle > 0 && handle <= nodes.size() ? nodes[handle - 1] : nullptr;
  }
  uint32_t window_node_new() override { return keep(zcls::window_create()); }
  uint32_t camera_node_new() override { return keep(zcls::camera_create()); }
  void node_set_name(uint32_t, const char*) override {}
  void node_set_active(uint32_t, bool) override {}
  void camera_set_window(uint32_t camera, uint32_t window) override {
    zcls::camera_set_window(node(camera), node(window));
  }
  void camera_set_world(uint32_t, uint32_t) override {}
  void camera_set_zone(uint32_t, uint32_t) override {}
  void camera_set_zoom(uint32_t camera, float zoom) override {
    zcls::camera_set_lod_scale(node(camera), zoom);
  }
  void camera_set_fov(uint32_t camera, float horizontal, float vertical) override {
    zcls::camera_set_fov_angles(node(camera), horizontal, vertical);
  }
  void camera_set_clip(uint32_t camera, float near_z, float far_z) override {
    zcls::camera_set_clip(node(camera), near_z, far_z);
  }
  void window_set_size(uint32_t window, int32_t width, int32_t height) override {
    zcls::window_set_size(node(window), width, height);
  }
  void window_set_pos(uint32_t window, int32_t x, int32_t y) override {
    zcls::window_set_origin(node(window), x, y);
  }
  ztwod::Rect display_rect() override { return {0, 0, 1147, 480}; }
  ztwod::Rect window_rect() override { return display_rect(); }
  void camera_window_rect(uint32_t camera, int32_t* x, int32_t* y, int32_t* width,
                          int32_t* height) override {
    auto* data = static_cast<zcls::Camera*>(node(camera)->data);
    zcls::window_origin(data->nodes[1], x, y);
    zcls::window_size(data->nodes[1], width, height);
  }
};

struct HudZoomProjectionHost : ztwod::Host {
  zimg::Texture* image_get(const char*) override { return nullptr; }
};

}  // namespace

TEST(resolution_guard_restores_idle_producer_viewport) {
  ResolutionStateGuard original;
  zvid::set_producer_canvas_rect(3, 5, 320, 180);
  zvid::set_producer_camera_rect(11, 13, 160, 90);
  {
    ResolutionStateGuard changed;
    zvid::set_producer_canvas_rect(0, 0, 64, 64);
    zvid::set_producer_camera_rect(0, 0, 32, 32);
  }
  const auto state = zvid::capture_producer_view_state_for_test();
  EXPECT(!state.view.present);
  EXPECT(state.canvas_available && state.canvas.x == 3 && state.canvas.y == 5 &&
         state.canvas.width == 320 && state.canvas.height == 180);
  EXPECT(state.camera_rect_available && state.camera_rect.x == 11 &&
         state.camera_rect.y == 13 && state.camera_rect.width == 160 &&
         state.camera_rect.height == 90);
}

TEST(resolution_original_modes_keep_their_sizes) {
  ResolutionStateGuard state;
  for (bool fix : {false, true}) {
    FixOn f(fix);
    const int32_t sizes[][3] = {{5, 640, 480},   {6, 800, 600},   {7, 1024, 768},
                                {8, 1152, 864},  {9, 1280, 1024}, {10, 1600, 1200}};
    for (const auto& s : sizes) {
      mech3::set_vmode(s[0]);
      EXPECT(mech3::render().w == s[1] && mech3::render().h == s[2]);
      EXPECT(mech3::display().w == s[1] && mech3::display().h == s[2]);
      EXPECT(mech3::window().w == s[1] && mech3::window().h == s[2]);
    }
    mech3::set_vmode(3);  // 320x240 doubled
    EXPECT(mech3::render().w == 320 && mech3::display().w == 640);
    mech3::set_vmode(5);
    mech3::set_vmode(4);  // keeps the sizes
    EXPECT(mech3::display().w == 640 && mech3::display().h == 480);
  }
}

TEST(resolution_new_modes_only_with_the_fix) {
  ResolutionStateGuard state;
  {
    FixOn f(false);
    mech3::set_vmode(5);
    for (int32_t m = 11; m <= mech3::kLastVMode; ++m) {
      mech3::set_vmode(m);  // the exe: an unknown mode keeps the sizes
      EXPECT(mech3::display().w == 640 && mech3::display().h == 480);
    }
  }
  FixOn f(true);
  const int32_t sizes[][3] = {{11, 1280, 720},  {12, 1600, 900},  {13, 1920, 1080},
                              {14, 2560, 1440}, {15, 3840, 2160}, {17, 2560, 1080},
                              {18, 3440, 1440}, {19, 3840, 1080}, {20, 5120, 1440}};
  for (const auto& s : sizes) {
    mech3::set_vmode(s[0]);
    EXPECT(mech3::render().w == s[1] && mech3::render().h == s[2]);
    int32_t cw = 0, ch = 0;  // the display: the 2D canvas over it (step 4, resolution_canvas_past_mode_10)
    EXPECT(mech3::vmode_canvas(s[0], &cw, &ch) && mech3::display().w == cw && mech3::display().h == ch);
  }
  mech3::Options& o = mech3::options();
  const int32_t keep_w = o.screen_w, keep_h = o.screen_h;
  // Custom modes keep the full requested frame, including 21:9 and 32:9.
  const int32_t shapes[][4] = {{2560, 1080, 2560, 1080}, {3440, 1440, 3440, 1440},
                               {3840, 1080, 3840, 1080}, {5120, 1440, 5120, 1440},
                               {7680, 2160, 7680, 2160}, {1280, 1024, 1280, 1024},
                               {1920, 1080, 1920, 1080}};
  for (const auto& s : shapes) {
    o.screen_w = s[0], o.screen_h = s[1];
    mech3::set_vmode(mech3::kCustomVMode);
    EXPECT(mech3::render().w == s[2] && mech3::render().h == s[3]);
  }
  o.screen_w = 2560, o.screen_h = 1080;
  mech3::set_vmode(mech3::kCustomVMode);
  EXPECT(mech3::display().w == 1138 && mech3::display().h == 480);  // canvas at native aspect
  o.screen_w = 10000, o.screen_h = 100;  // invalid short height is bounded; no 16:9 crop
  mech3::set_vmode(mech3::kCustomVMode);
  EXPECT(mech3::render().w == 7680 && mech3::display().w == 7680 && mech3::display().h == 480);
  o.screen_w = keep_w, o.screen_h = keep_h;
  mech3::set_vmode(5);
}

TEST(resolution_range_and_list) {
  RangeEngine e;
  int32_t lo = 0, hi = 0;
  {
    FixOn f(false);
    e.video_mode_range(0, &lo, &hi);  // 4 MB free: 1024x768 cut to 800x600
    EXPECT(lo == 5 && hi == 6);
    e.video_mode_range(-1, &lo, &hi);
    EXPECT(lo == 3 && hi == 5);
  }
  FixOn f(true);
  e.video_mode_range(0, &lo, &hi);
  EXPECT(lo == 5 && hi == mech3::kLastVMode);
  e.video_mode_range(-1, &lo, &hi);  // software stays as it was
  EXPECT(lo == 3 && hi == 5);

  mech3::ResolutionCycle list(e);
  list.rebuild(0);
  std::vector<std::string> labels;
  for (auto* it : list.items) labels.push_back(it->text ? it->text : "");
  EXPECT(list.count() == 16);                                                      // 5..20
  EXPECT(list.count() == 16 && labels[3] == "msg4058" && labels[5] == "msg4060");  // 8..10 by name
  EXPECT(list.count() == 16 && labels[8] == "1920x1080" && list.value_at(8) == 13);
  EXPECT(list.count() == 16 && list.value_at(11) == mech3::kCustomVMode);
  EXPECT(list.count() == 16 && list.value_at(15) == 20 && labels[15] == "5120x1440");
  list.rebuild(-1);
  EXPECT(list.count() == 2);  // software: 3 and 5
}

TEST(resolution_ultrawide_bounds_preserve_valid_aspects) {
  ResolutionStateGuard state;
  FixOn enabled(true);
  // Oversized 16:9, 32:9 and square requests fit uniformly. Extreme inputs
  // exercise bounded integer arithmetic rather than overflow or allocation.
  const int32_t cases[][4] = {{5120, 2880, 3840, 2160},
                              {10240, 2880, 7680, 2160},
                              {2147483647, 2147483647, 2160, 2160},
                              {-2147483647, -2147483647, 640, 480}};
  for (const auto& size : cases) {
    mech3::options().screen_w = size[0];
    mech3::options().screen_h = size[1];
    int32_t width = 0, height = 0;
    EXPECT(mech3::vmode_size(mech3::kCustomVMode, &width, &height));
    EXPECT(width == size[2] && height == size[3]);
  }
}

// #559: an HD movie's frame in the window, as fmv_stretch frames the 16-bit
// movies. INTRO is letterboxed in rows 79-400 of 480, so 158-801 of its
// 1280x960 HD clip.
TEST(resolution_hd_movie_frame_keeps_the_movies_shape) {
  struct Case {
    float window_w, window_h;
    int src_top, src_bottom;
    float x, y, w, h;
  };
  const Case cases[] = {
      {3440, 1440, 158, 801, 288.9f, 0, 2862.1f, 1440},   // height-capped, centred
      {1920, 1080, 158, 801, 0, 57.0f, 1920, 966.0f},     // fills the width
      {2560, 1080, 158, 801, 206.7f, 0, 2146.6f, 1080},   // height-capped
      {1280, 960, 158, 801, 0, 0, 1280, 960},             // 4:3: the whole frame
      {3440, 1440, -1, -1, 760, 0, 1920, 1440},           // no shape: the whole frame 4:3
  };
  for (const Case& c : cases) {
    const sdlfe::FitRect r = sdlfe::movie_frame_fit(c.window_w, c.window_h, 1280, 960, c.src_top, c.src_bottom);
    const bool matches = std::fabs(r.x - c.x) < 0.5f && std::fabs(r.y - c.y) < 0.5f &&
                         std::fabs(r.w - c.w) < 0.5f && std::fabs(r.h - c.h) < 0.5f;
    if (!matches)
      std::printf("  %gx%g rows %d-%d: %.1f,%.1f %.1fx%.1f\n", c.window_w, c.window_h, c.src_top, c.src_bottom, r.x,
                  r.y, r.w, r.h);
    EXPECT(matches);
  }
}

TEST(resolution_ultrawide_hud_and_pointer_share_the_frame) {
  ResolutionStateGuard state;
  FixOn enabled(true);
  for (const auto& size : {std::array<int32_t, 2>{3440, 1440}, {5120, 1440}, {3840, 1080}}) {
    mech3::options().screen_w = size[0];
    mech3::options().screen_h = size[1];
    mech3::set_vmode(mech3::kCustomVMode);
    const auto& canvas = mech3::display();
    const sdlfe::FrameShape shape{size[0], size[1], true, canvas.w, canvas.h};
    const auto fit = sdlfe::fit_rect(float(size[0]), float(size[1]), shape);
    EXPECT(fit.x == 0 && fit.y == 0 && fit.w == size[0] && fit.h == size[1]);
    for (float fraction : {.1f, .5f, .9f}) {
      float x = 0, y = 0, logical_x = 0, logical_y = 0;
      sdlfe::frame_to_window(canvas.w * fraction, canvas.h * fraction, float(size[0]),
                             float(size[1]), shape, &x, &y);
      EXPECT(std::fabs(x - size[0] * fraction) < .001f);
      EXPECT(std::fabs(y - size[1] * fraction) < .001f);
      sdlfe::window_to_frame(x, y, float(size[0]), float(size[1]), shape, &logical_x, &logical_y);
      EXPECT(std::fabs(logical_x - canvas.w * fraction) < .001f);
      EXPECT(std::fabs(logical_y - canvas.h * fraction) < .001f);
    }
    int32_t right[] = {550, 380}, left[] = {20, 380}, centre[] = {280, 10};
    EXPECT(mech3::hud_anchor("MFD", "position", canvas.w, canvas.h, right));
    EXPECT(right[0] == canvas.w - 90 && right[1] == 380);
    EXPECT(mech3::hud_anchor("TARGET", "position", canvas.w, canvas.h, left));
    EXPECT(left[0] == 20 && left[1] == 380);
    EXPECT(mech3::hud_anchor("COMPASS", "tape", canvas.w, canvas.h, centre));
    EXPECT(centre[0] == 280 + (canvas.w - 640) / 2);
    float cursor[] = {canvas.w * .5f, canvas.h * .5f};
    mech3::screen_to_render(cursor);
    EXPECT(std::fabs(cursor[0] - size[0] * .5f) < .001f && cursor[1] == size[1] * .5f);
    mech3::render_to_screen(cursor);
    EXPECT(std::fabs(cursor[0] - canvas.w * .5f) < .001f && cursor[1] == 240);
  }
}

TEST(resolution_camera_4_3_is_the_original) {
  ResolutionStateGuard state;
  for (bool fix : {false, true}) {
    FixOn f(fix);
    const int32_t shapes[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1600, 1200}, {320, 240}};
    for (const auto& s : shapes)
      for (float v : {1.0471976f, 0.7f, 1.2f}) EXPECT(camera_h_at(s[0], s[1], v) == linear(s[0], s[1], v));
  }
}

TEST(resolution_camera_wide_keeps_the_4_3_look) {
  ResolutionStateGuard state;
  const float v = 1.0471976f;
  const double look = squeeze(linear(640, 480, v), v, 640, 480);  // about 0.9175
  EXPECT(std::fabs(look - 0.9175) < 1e-3);
  {
    FixOn f(false);  // the original's linear rule squeezes 16:9 further
    EXPECT(camera_h_at(1920, 1080) == linear(1920, 1080, v));
    EXPECT(squeeze(camera_h_at(1920, 1080), v, 1920, 1080) < 0.8);
  }
  FixOn f(true);
  const int32_t shapes[][2] = {{1920, 1080}, {1280, 720},  {2560, 1080}, {3440, 1440},
                               {5120, 1440}, {7680, 2160}, {1280, 1024}, {3840, 2160}};
  for (const auto& s : shapes) {
    const float hf = camera_h_at(s[0], s[1]);
    EXPECT(std::fabs(squeeze(hf, v, s[0], s[1]) - look) < 1e-5);
  }
  EXPECT(std::fabs(camera_h_at(1920, 1080) * 57.29578 - 96.4) < 0.1);  // degrees across
}

// The wired hooks' targets: 0x004f3ee0 reads what 0x004f3d90 set.
TEST(resolution_camera_angles_on_a_node) {
  zcls::Node node{};
  zcls::Camera cam{};
  node.data = &cam;
  node.put<int32_t>(0x34, 1);
  cam.put(0xd8, 1.0f), cam.put(0xdc, 1.0f);
  EXPECT(zcls::camera_set_fov_angles(&node, 1.6825f, 1.0471976f) == 0);
  float h = 0, v = 0;
  EXPECT(zcls::camera_get_fov_angles(&node, &h, &v) == 0);
  EXPECT(h == 1.6825f && v == 1.0471976f);
  EXPECT(cam.get<float>(0xe8) == 1.6825f);  // the angles setter does not cap at 80 degrees
  node.put<int32_t>(0x34, 5);
  EXPECT(zcls::camera_get_fov_angles(&node, &h, &v) == 3);  // not a camera
}

// The HUD by anchors (resolution.md step 4, hud.md section 5): V640x480's
// positions, each moved by its piece's anchor, give every larger block
// hud.zrd ships, piece for piece; sizes and widths have no anchor. 1.0's
// hud.zrd has only V800x600 and V1024x768 of the five (1.2 adds the other
// three; assets.md, Data versions); the blocks a version lacks are skipped.
TEST(resolution_hud_anchors_make_the_original_blocks) {
  const std::string zbd = std::string(MW3_GAME_DIR) + "/zbd/reader.zbd";
  if (!std::filesystem::exists(zbd)) return;
  zrdr::init();
  zrdr::close_archives(true);
  EXPECT(zrdr::open_archive(zbd.c_str(), true));
  zrdr::Node* hud = zrdr::load("hud.zrd");
  EXPECT(hud != nullptr);
  if (!hud) return;
  zrdr::Node* base = zrdr::find(hud, "V640x480");
  struct Block { const char* name; int32_t w, h; };
  const Block blocks[] = {{"V800x600", 800, 600}, {"V1024x768", 1024, 768}, {"V1152x864", 1152, 864},
                          {"V1280x1024", 1280, 1024}, {"V1600x1200", 1600, 1200}};
  const char* keys[][2] = {{"MFD", "position"}, {"TARGET", "position"}, {"WEAPONS", "position"},
                           {"EQUIPMENT", "position"}, {"COMPASS", "tape"}, {"COMPASS", "frame"},
                           {"TIMER", "position"}, {"GAUGES", "speed_frame"}, {"GAUGES", "fuel_frame"},
                           {"GAUGES", "heat_bar"}, {"GAUGES", "heat_meter"}, {"GAUGES", "heat_text"},
                           {"GAUGES", "heat_arrow"}, {"GAUGES", "coolant_frame"}};
  int same = 0, compared = 0, found = 0;
  for (const Block& b : blocks) {
    zrdr::Node* blk = zrdr::find(hud, b.name);
    if (!blk) {
      std::printf("hud anchors: no %s in this data\n", b.name);
      continue;
    }
    ++found;
    for (const auto& k : keys) {
      int32_t p[2], want[2];
      if (!zrdr::get_ivec2(zrdr::find(base, k[0]), k[1], p) || !zrdr::get_ivec2(zrdr::find(blk, k[0]), k[1], want))
        continue;
      ++compared;
      EXPECT(mech3::hud_anchor(k[0], k[1], b.w, b.h, p));
      if (p[0] == want[0] && p[1] == want[1]) ++same;
      else std::printf("anchor %s %s at %s: %d %d, the block %d %d\n", k[0], k[1], b.name, p[0], p[1], want[0], want[1]);
    }
  }
  std::printf("hud anchors: %d of %d positions in the %d larger blocks made from V640x480\n", same, compared, found);
  EXPECT(found >= 2 && compared == 14 * found && same == compared);
  int32_t q[2] = {75, 100};
  EXPECT(!mech3::hud_anchor("MFD", "size", 1920, 1080, q) && q[0] == 75 && q[1] == 100);
  zrdr::free_node(hud);
  zrdr::close_archives(true);
}

// The canvas past mode 10 (resolution.md step 4): 480 high and the frame's
// shape (the art scale its height over 480), the display rect the canvas and the render and
// window rects the frame, the points and rects between them; modes 3..10 and
// the fix off as the original.
TEST(resolution_canvas_past_mode_10) {
  ResolutionStateGuard state;
  {
    FixOn on(true);
    const int32_t sizes[][3] = {{5, 640, 480},   {10, 1600, 1200}, {11, 853, 480}, {12, 853, 480},
                                {13, 853, 480},  {14, 853, 480},   {15, 853, 480}, {17, 1138, 480},
                                {18, 1147, 480}, {19, 1707, 480},  {20, 1707, 480}};
    for (const auto& s : sizes) {
      int32_t w = 0, h = 0;
      EXPECT(mech3::vmode_canvas(s[0], &w, &h) && w == s[1] && h == s[2]);
    }
    mech3::set_vmode(13);
    EXPECT(mech3::render().w == 1920 && mech3::render().h == 1080);
    EXPECT(mech3::window().w == 1920 && mech3::window().h == 1080);
    EXPECT(mech3::display().w == 853 && mech3::display().h == 480);
    EXPECT(mech3::canvas_scaled());
    float p[2] = {426.5f, 240};
    mech3::screen_to_render(p);
    EXPECT(p[0] == 960 && p[1] == 540);
    mech3::render_to_screen(p);
    EXPECT(p[0] == 426.5f && p[1] == 240);
    int32_t x = 640, y = 240, w = 64, h = 48;  // whole frame pixels, the far edge rounded down
    mech3::canvas_to_render(&x, &y, &w, &h);
    EXPECT(x == 1440 && y == 540 && w == 144 && h == 108);
    mech3::set_vmode(5);
    EXPECT(!mech3::canvas_scaled());
    float q[2] = {100, 100};
    mech3::screen_to_render(q);
    EXPECT(q[0] == 100 && q[1] == 100);
    mech3::set_vmode(3);  // the original's doubling stays
    mech3::screen_to_render(q);
    EXPECT(q[0] == 50 && q[1] == 50);
  }
  {
    FixOn off(false);
    int32_t w = 0, h = 0;
    EXPECT(!mech3::vmode_canvas(13, &w, &h));
    mech3::set_vmode(7);
    EXPECT(mech3::display().w == 1024 && mech3::render().w == 1024 && !mech3::canvas_scaled());
  }
}

TEST(resolution_hud_zoom_window_maps_to_render_and_projection) {
  ResolutionStateGuard state;
  zfix::options().any_resolution = true;
  mech3::options().screen_w = 3440;
  mech3::options().screen_h = 1440;
  mech3::set_vmode(mech3::kCustomVMode);
  EXPECT(mech3::render().w == 3440 && mech3::render().h == 1440);
  EXPECT(mech3::display().w == 1147 && mech3::display().h == 480);
  EXPECT(mech3::canvas_scaled());

  HudZoomProjectionHooks hooks;
  HudZoomProjectionHost host;
  mech3::set_hud_hooks(&hooks);
  ztwod::set_host(&host);
  auto* main_window = zcls::window_create();
  zcls::window_set_size(main_window, 3440, 1440);
  zcls::window_set_origin(main_window, 0, 0);
  auto* main_camera_node = zcls::camera_create();
  zcls::camera_set_window(main_camera_node, main_window);
  auto* main_camera = static_cast<zcls::Camera*>(main_camera_node->data);
  zcls::camera_set_fov_angles(main_camera_node, 1.0f, 1.0f);
  zcls::camera_set_clip(main_camera_node, 1.0f, 1000.0f);
  zmod::set_camera(main_camera);
  {
    mech3::HudZoomWindow zoom(10, 0x172, 0x5a, 0x5a);
    zoom.zoom = 1.0f;
    zoom.follow(10 + 0x5a / 2, 0x172 + 0x5a / 2);
    EXPECT(zoom.rect.left == 10 && zoom.rect.top == 0x172 &&
           zoom.rect.right == 10 + 0x5a && zoom.rect.bottom == 0x172 + 0x5a);

    int32_t x = 0, y = 0, width = 0, height = 0;
    hooks.camera_window_rect(zoom.view.camera, &x, &y, &width, &height);
    int32_t expected_x = zoom.rect.left, expected_y = zoom.rect.top;
    int32_t expected_width = zoom.rect.right - zoom.rect.left;
    int32_t expected_height = zoom.rect.bottom - zoom.rect.top;
    mech3::canvas_to_render(&expected_x, &expected_y, &expected_width, &expected_height);
    EXPECT(x == expected_x && y == expected_y && width == expected_width &&
           height == expected_height);
    EXPECT(width >= 269 && width <= 271 && height >= 269 && height <= 271);
    EXPECT(x >= 29 && x <= 31 && y >= 1109 && y <= 1111);
    EXPECT(x + width / 2 >= 164 && x + width / 2 <= 166 &&
           y + height / 2 >= 1244 && y + height / 2 <= 1246);

    auto* zoom_camera = static_cast<zcls::Camera*>(hooks.node(zoom.view.camera)->data);
    zmod::set_camera(zoom_camera);
    const zmth::Projection& projection = zmth::projection();
    EXPECT(projection.half_w == 135.0f && projection.half_h == 135.0f);
    // set_camera stores the zoom window's centre in render pixels: its origin
    // plus half its size. set_projection adds no pixel-centre offset here.
    EXPECT(projection.cx == static_cast<float>(x) + width * 0.5f &&
           projection.cy == static_cast<float>(y) + height * 0.5f);
  }

  zmod::set_camera(main_camera);
  int32_t main_x = -1, main_y = -1, main_width = 0, main_height = 0;
  zcls::window_origin(main_window, &main_x, &main_y);
  zcls::window_size(main_window, &main_width, &main_height);
  EXPECT(main_x == 0 && main_y == 0 && main_width == 3440 && main_height == 1440);
  EXPECT(zmth::projection().half_w == 1720.0f && zmth::projection().half_h == 720.0f);

  for (auto it = hooks.nodes.rbegin(); it != hooks.nodes.rend(); ++it)
    EXPECT(zcls::node_delete(*it) == 0);
  EXPECT(zcls::node_delete(main_camera_node) == 0);
  EXPECT(zcls::node_delete(main_window) == 0);
}

// Issue 467: as the zoom opens or closes, its window is held at its 2-pixel
// minimum. At a screen edge, set_view_rect's clamp moved only one edge and
// left it 0 wide or 0 high, which crashed the Core Critical renderer. With the
// bug fixes on it keeps its size; with them off it plays as the exe did.
TEST(resolution_hud_zoom_window_keeps_size_at_edges) {
  ResolutionStateGuard state;
  zfix::options().any_resolution = true;
  mech3::options().screen_w = 3440;
  mech3::options().screen_h = 1440;
  mech3::set_vmode(mech3::kCustomVMode);

  HudZoomProjectionHooks hooks;
  HudZoomProjectionHost host;
  mech3::set_hud_hooks(&hooks);
  ztwod::set_host(&host);

  struct ReticlePoint {
    int32_t x, y;
  };
  // The reticle's extremes on the 1147 x 480 canvas: left, right, top, bottom.
  constexpr ReticlePoint edges[] = {{0, 240}, {1146, 240}, {573, 0}, {573, 480}};
  for (const bool fixes_on : {true, false}) {
    zfix::options().fixed = fixes_on;
    int collapsed_edges = 0;
    for (const ReticlePoint& edge : edges) {
      mech3::HudZoomWindow zoom(10, 0x172, 0x5a, 0x5a);
      zoom.zoom = 0.01f;  // 90 x 0.01 rounds below 2, so the window is held at 2 x 2
      zoom.follow(edge.x, edge.y);
      const int32_t rect_width = zoom.rect.right - zoom.rect.left;
      const int32_t rect_height = zoom.rect.bottom - zoom.rect.top;
      int32_t x = 0, y = 0, width = 0, height = 0;
      hooks.camera_window_rect(zoom.view.camera, &x, &y, &width, &height);
      if (fixes_on) {
        EXPECT(rect_width == 2 && rect_height == 2);
        EXPECT(width > 0 && height > 0);
      }
      const bool collapsed = rect_width <= 0 || rect_height <= 0;
      // The target marker projects through the zoom view only when it has area.
      EXPECT(zoom.has_view_area() == !collapsed);
      if (collapsed) ++collapsed_edges;
    }
    // Every edge collapses as in the exe with the fixes off.
    if (!fixes_on) EXPECT(collapsed_edges == 4);
  }
  // A window wider than the space inside the border, wholly past its left
  // edge, is cut to that space instead of overhanging the right border.
  zfix::options().fixed = true;
  {
    mech3::HudZoomWindow zoom(10, 0x172, 0x5a, 0x5a);
    int32_t x = -6000, y = 100, width = 5000, height = 10;
    zoom.set_view_rect(&x, &y, &width, &height);
    EXPECT(zoom.rect.left == 2 && zoom.rect.right == 1145);
    EXPECT(x == 2 && width == 1143);
  }
  for (auto it = hooks.nodes.rbegin(); it != hooks.nodes.rend(); ++it)
    EXPECT(zcls::node_delete(*it) == 0);
}

// #751, the live view test build: in torso mode the draw puts the reticle
// where the mouse read so far will leave it, then puts the step's place back
// before restore. The reticle and its open zoom window must end exactly as
// the step left them, or the next step would aim from a drawn place.
TEST(resolution_hud_reticle_drawn_place_is_put_back) {
  ResolutionStateGuard state;
  zfix::options().any_resolution = true;
  mech3::options().screen_w = 3440;
  mech3::options().screen_h = 1440;
  mech3::set_vmode(mech3::kCustomVMode);
  HudZoomProjectionHooks hooks;
  HudZoomProjectionHost host;
  mech3::set_hud_hooks(&hooks);
  ztwod::set_host(&host);
  {
    mech3::HudReticle reticle("ret_on", "ret_off");
    reticle.zoom.zoom = 1.0f;  // the zoom window open: follow moves it
    // The step's place, as place leaves it (its aim needs a world).
    reticle.set_pos(300, 200);
    reticle.zoom.follow(reticle.get_x(), reticle.get_y());
    const ztwod::Rect step_rect = reticle.zoom.rect;
    int32_t step_view[4];
    hooks.camera_window_rect(reticle.zoom.view.camera, &step_view[0], &step_view[1], &step_view[2],
                             &step_view[3]);

    // Two draws before one put-back, as two frames would never do but a
    // second call must not forget the step's place.
    reticle.draw_at(0.5f, -0.25f);
    const int32_t drawn_x = reticle.get_x();
    EXPECT(drawn_x != 300 && reticle.zoom.rect.left != step_rect.left);
    reticle.draw_at(-0.75f, 0.5f);
    reticle.draw_back();

    EXPECT(!reticle.drawn_moved);
    EXPECT(reticle.get_x() == 300 && reticle.get_y() == 200);
    EXPECT(reticle.zoom.rect.left == step_rect.left && reticle.zoom.rect.top == step_rect.top &&
           reticle.zoom.rect.right == step_rect.right && reticle.zoom.rect.bottom == step_rect.bottom);
    int32_t view[4];
    hooks.camera_window_rect(reticle.zoom.view.camera, &view[0], &view[1], &view[2], &view[3]);
    EXPECT(std::memcmp(view, step_view, sizeof view) == 0);
    // Nothing to put back: the place stays.
    reticle.draw_back();
    EXPECT(reticle.get_x() == 300 && reticle.get_y() == 200);
  }
  for (auto it = hooks.nodes.rbegin(); it != hooks.nodes.rend(); ++it)
    EXPECT(zcls::node_delete(*it) == 0);
}

namespace {
// A pinhole camera at the origin looking down +z: a render-space point at
// depth 1/s[2] lands at (x * depth, y * depth, depth).
struct PinholeHooks : HudZoomProjectionHooks {
  int prepared = 0;
  void view_prepare() override { ++prepared; }
  void unproject_world(const float s[3], float out[3]) override {
    const float depth = 1.0f / s[2];
    out[0] = s[0] * depth, out[1] = s[1] * depth, out[2] = depth;
  }
};
}  // namespace

// #751: in torso mode the zoom window looked at the step's hit point, so its
// view moved at the step rate while the reticle round it moved every frame.
// It now looks along the ray through the drawn reticle at the step's aim
// distance, and the step's aim (what the weapons use) is left alone.
TEST(resolution_hud_zoom_looks_through_the_drawn_reticle) {
  ResolutionStateGuard state;
  zfix::options().any_resolution = true;
  mech3::options().screen_w = 3440;
  mech3::options().screen_h = 1440;
  mech3::set_vmode(mech3::kCustomVMode);
  PinholeHooks hooks;
  HudZoomProjectionHost host;
  mech3::set_hud_hooks(&hooks);
  ztwod::set_host(&host);
  {
    mech3::HudReticle reticle("ret_on", "ret_off");
    reticle.set_pos(300, 200);
    reticle.aim_distance = 120.0f;
    reticle.aim_point[0] = 7.0f;

    reticle.draw_at(0.5f, -0.25f);
    float right[3];
    reticle.drawn_aim_point(right);
    reticle.draw_at(-0.5f, -0.25f);
    float left[3];
    reticle.drawn_aim_point(left);
    reticle.draw_back();

    EXPECT(hooks.prepared == 2);
    // Each look is on its own ray, 120 from that ray's point at depth 1.
    for (const float* look : {right, left}) {
      const float near_x = look[0] / look[2], near_y = look[1] / look[2];
      const float dx = look[0] - near_x, dy = look[1] - near_y, dz = look[2] - 1.0f;
      EXPECT(std::fabs(std::sqrt(dx * dx + dy * dy + dz * dz) - 120.0f) < 0.01f);
    }
    EXPECT(right[0] > left[0]);  // the look followed the reticle across the screen
    EXPECT(reticle.aim_distance == 120.0f && reticle.aim_point[0] == 7.0f);

    // #715 draws the zoom camera at its step blend between steps and skips
    // placing it; the drawn aim above is only seen if the window places its
    // camera again in those frames, and only while the live view has set one.
    mech3::HudZoomWindow& zoom = reticle.zoom;
    const bool kept_blended = zoom.drawing_blended;
    zoom.drawing_blended = false;
    EXPECT(zoom.places_own_camera());  // a step: always
    zoom.drawing_blended = true;
    EXPECT(!zoom.places_own_camera());  // between steps, live view off: the step blend
    mech3::HudZoomWindow::set_drawn_aim(right);
    EXPECT(zoom.places_own_camera());  // between steps, live view aiming it
    mech3::HudZoomWindow::set_drawn_aim(nullptr);
    EXPECT(!zoom.places_own_camera());
    zoom.drawing_blended = kept_blended;
  }
  for (auto it = hooks.nodes.rbegin(); it != hooks.nodes.rend(); ++it)
    EXPECT(zcls::node_delete(*it) == 0);
}

// Issue 860: the mouse moves the reticle once a fixed step. A frame drawn
// between two steps puts the reticle and the zoom window at the blend of
// their two step places, as the world is blended, so they move at the frame
// rate; draw_end puts the step's own places back. A window reopened after a
// shut step starts at its new place instead of sliding from where it closed.
TEST(resolution_hud_reticle_and_zoom_window_drawn_between_step_places) {
  ResolutionStateGuard state;
  zfix::options().any_resolution = true;
  mech3::options().screen_w = 3440;
  mech3::options().screen_h = 1440;
  mech3::set_vmode(mech3::kCustomVMode);

  HudZoomProjectionHooks hooks;
  HudZoomProjectionHost host;
  mech3::set_hud_hooks(&hooks);
  ztwod::set_host(&host);
  const bool was_in_steps = mech3::hud_in_steps();
  mech3::set_hud_in_steps(true);
  {
    mech3::HudReticle reticle("ret_on", "ret_off");
    mech3::HudZoomWindow& zoom = reticle.zoom;
    // A fixed step as HudReticle::place and Hud::lock_step run it: the
    // reticle's place, the window following it, then both steps recorded.
    auto step = [&](int32_t x, int32_t y) {
      reticle.set_pos(x, y);
      zoom.follow(x, y);
      mech3::count_hud_step();
      reticle.step_done(mech3::hud_step_number());
      zoom.step_done(mech3::hud_step_number());
    };
    auto same_rect = [](const ztwod::Rect& a, const ztwod::Rect& b) {
      return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
    };
    // Before any step and on the first one, the reticle is drawn where it is:
    // the step count starts at 0 like its last step's, and it must not slide
    // in from the screen's corner.
    reticle.set_pos(300, 200);
    const int32_t first_x = reticle.x, first_y = reticle.y;
    reticle.draw_begin(0.5f);
    EXPECT(reticle.x == first_x && reticle.y == first_y && !reticle.drawing_blended);
    reticle.draw_end();
    zoom.zoom = 1.0f;  // open: both of its scale's step ends full size
    zoom.zoom_before_step = 1.0f;
    step(300, 200);
    reticle.draw_begin(0.5f);
    EXPECT(reticle.x == first_x && reticle.y == first_y);
    reticle.draw_end();
    step(340, 220);
    const ztwod::Rect step_rect = zoom.rect;

    reticle.draw_begin(0.5f);
    zoom.draw_begin(0.5f);
    EXPECT(reticle.x == 320 && reticle.y == 210);
    EXPECT(zoom.rect.left == step_rect.left - 20 && zoom.rect.top == step_rect.top - 10);
    EXPECT(zoom.rect.right - zoom.rect.left == step_rect.right - step_rect.left);
    zoom.draw_end();
    reticle.draw_end();
    EXPECT(reticle.x == 340 && reticle.y == 220 && same_rect(zoom.rect, step_rect));
    EXPECT(!reticle.drawing_blended && !zoom.drawing_blended);

    // Shut for a step, then reopened elsewhere: drawn at the new place at once.
    zoom.flags |= ztwod::kHidden;
    zoom.zoom = 0.0f;
    step(600, 300);
    zoom.flags &= ~ztwod::kHidden;
    zoom.zoom = 1.0f;
    step(150, 120);
    const ztwod::Rect reopened_rect = zoom.rect;
    // It grows from nothing (its size is blended from 0), about its new centre.
    auto centre_x = [](const ztwod::Rect& r) { return (r.left + r.right) / 2; };
    auto centre_y = [](const ztwod::Rect& r) { return (r.top + r.bottom) / 2; };
    zoom.draw_begin(0.5f);
    EXPECT(std::abs(centre_x(zoom.rect) - centre_x(reopened_rect)) <= 1 &&
           std::abs(centre_y(zoom.rect) - centre_y(reopened_rect)) <= 1);
    zoom.draw_end();

    // Reopened as the game does it: shown at scale 0 (follow places it before
    // grow), then growing. The step after the reopening one already blends
    // the place, so the opening window doesn't hop once at 30 Hz.
    zoom.flags |= ztwod::kHidden;
    zoom.zoom = 0.0f;
    step(600, 300);
    zoom.flags &= ~ztwod::kHidden;
    step(200, 100);
    const ztwod::Rect opening_rect = zoom.rect;
    zoom.zoom = 0.5f;
    step(240, 140);
    const ztwod::Rect grown_rect = zoom.rect;
    zoom.draw_begin(0.5f);
    const int32_t middle_x = (centre_x(opening_rect) + centre_x(grown_rect)) / 2;
    const int32_t middle_y = (centre_y(opening_rect) + centre_y(grown_rect)) / 2;
    EXPECT(std::abs(centre_x(zoom.rect) - middle_x) <= 1 &&
           std::abs(centre_y(zoom.rect) - middle_y) <= 1);
    zoom.draw_end();
  }
  mech3::set_hud_in_steps(was_in_steps);
  for (auto it = hooks.nodes.rbegin(); it != hooks.nodes.rend(); ++it)
    EXPECT(zcls::node_delete(*it) == 0);
}

// #751 with issue 860: the frame's draw blends the reticle and zoom window
// between their step places (Hud::draw_begin), then the live view draws them
// where the mouse read so far leaves them (draw_at). The live place wins for
// the draw; draw_back returns to the blend and draw_end to the step's place,
// so the next step starts from exactly what the step left.
TEST(resolution_hud_live_reticle_over_the_step_blend_is_put_back) {
  ResolutionStateGuard state;
  zfix::options().any_resolution = true;
  mech3::options().screen_w = 3440;
  mech3::options().screen_h = 1440;
  mech3::set_vmode(mech3::kCustomVMode);
  HudZoomProjectionHooks hooks;
  HudZoomProjectionHost host;
  mech3::set_hud_hooks(&hooks);
  ztwod::set_host(&host);
  const bool was_in_steps = mech3::hud_in_steps();
  mech3::set_hud_in_steps(true);
  {
    mech3::HudReticle reticle("ret_on", "ret_off");
    mech3::HudZoomWindow& zoom = reticle.zoom;
    zoom.zoom = 1.0f;
    zoom.zoom_before_step = 1.0f;
    auto step = [&](int32_t x, int32_t y) {
      reticle.set_pos(x, y);
      zoom.follow(x, y);
      mech3::count_hud_step();
      reticle.step_done(mech3::hud_step_number());
      zoom.step_done(mech3::hud_step_number());
    };
    step(300, 200);
    step(340, 220);
    const int32_t step_x = reticle.x, step_y = reticle.y;
    const ztwod::Rect step_rect = zoom.rect;

    // The order of the frame's draw (app_states.cpp, BlendedDrawScope).
    reticle.draw_begin(0.5f);
    zoom.draw_begin(0.5f);
    const int32_t blended_x = reticle.x, blended_y = reticle.y;
    reticle.draw_at(0.5f, -0.25f);
    const bool live_place_drawn = reticle.x != blended_x && reticle.x != step_x;
    reticle.draw_back();
    const bool back_at_the_blend = reticle.x == blended_x && reticle.y == blended_y;
    zoom.draw_end();
    reticle.draw_end();

    EXPECT(live_place_drawn);
    EXPECT(back_at_the_blend);
    EXPECT(reticle.x == step_x && reticle.y == step_y);
    EXPECT(zoom.rect.left == step_rect.left && zoom.rect.top == step_rect.top &&
           zoom.rect.right == step_rect.right && zoom.rect.bottom == step_rect.bottom);
    EXPECT(!reticle.drawing_blended && !zoom.drawing_blended && !reticle.drawn_moved);
    EXPECT(!zoom.left_steps);  // the next step still blends from this one
  }
  mech3::set_hud_in_steps(was_in_steps);
  for (auto it = hooks.nodes.rbegin(); it != hooks.nodes.rend(); ++it)
    EXPECT(zcls::node_delete(*it) == 0);
}
