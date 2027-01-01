#include <algorithm>
#include <array>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "crt/msvc_rand.h"
#include "frontend/sdl/gpu_hud.h"
#include "platform/rgb565.hpp"
#include "frontend/sdl/hud_selection_adapter.h"
#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sdl_render3d.h"
#include "frontend/sdl/sdl_twod_host.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zrender/zrndr_blur.h"
#include "gamez/zrender/zrndr_prim2d.h"
#include "gamez/zrender/zrndr_ripple.h"
#include "gamez/zrender/zrndr_span.h"
#include "gamez/zrender/zrndr_tint.h"
#include "gamez/ztwod/twod.h"
#include "gamez/zutil/zutl_path.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "gamez/zvideo/zvid_format.h"
#include "mech3/app_engine.h"
#include "mech3/hud.h"
#include "platform/prepared_hud.h"
#include "upgrades/hud/hud_records.h"

namespace {
int random_calls = 0;
int32_t fixed_random() {
  ++random_calls;
  return 12345;
}
void require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
#if defined(_WIN32)
int fd_dup(int descriptor) { return _dup(descriptor); }
int fd_dup2(int from, int to) { return _dup2(from, to); }
int fd_number(std::FILE* file) { return _fileno(file); }
void fd_close(int descriptor) { _close(descriptor); }
#else
int fd_dup(int descriptor) { return dup(descriptor); }
int fd_dup2(int from, int to) { return dup2(from, to); }
int fd_number(std::FILE* file) { return fileno(file); }
void fd_close(int descriptor) { close(descriptor); }
#endif
// Restore stderr even when a HUD assertion throws, so failures remain visible.
class StderrCapture {
 public:
  explicit StderrCapture(const std::filesystem::path& path) {
#if defined(_WIN32)
    file_ = _wfopen(path.c_str(), L"w+b");
#else
    file_ = std::fopen(path.c_str(), "w+b");
#endif
    require(file_ != nullptr, "Cannot create HUD diagnostic capture");
    std::fflush(stderr);
    saved_ = fd_dup(fd_number(stderr));
    if (saved_ < 0 || fd_dup2(fd_number(file_), fd_number(stderr)) < 0) {
      if (saved_ >= 0) fd_close(saved_);
      std::fclose(file_);
      throw std::runtime_error("Cannot redirect HUD diagnostics");
    }
  }
  ~StderrCapture() {
    std::fflush(stderr);
    fd_dup2(saved_, fd_number(stderr));
    fd_close(saved_);
    std::fclose(file_);
  }
  StderrCapture(const StderrCapture&) = delete;
  StderrCapture& operator=(const StderrCapture&) = delete;
  std::string text() {
    require(std::fflush(stderr) == 0, "Cannot flush HUD diagnostics");
    std::rewind(file_);
    std::string result;
    for (int c; (c = std::fgetc(file_)) != EOF;) result += static_cast<char>(c);
    require(!std::ferror(file_), "Cannot read HUD diagnostics");
    return result;
  }

 private:
  std::FILE* file_{};
  int saved_ = -1;
};
template <class Function>
void rejects(Function function) {
  bool rejected = false;
  try {
    function();
  } catch (const std::runtime_error&) {
    rejected = true;
  }
  require(rejected, "Malformed HUD input was accepted");
}
class Recorder : public sdlfe::FrameRenderer {
 public:
  struct Draw {
    platform::Primitive primitive;
    std::vector<platform::TLVertex> vertices;
    platform::DrawState state;
  };
  struct ImageRecord {
    int width;
    int height;
    std::vector<uint32_t> pixels;
  };
  std::vector<Draw> draws;
  struct Screen2DBatch {
    std::vector<cc::geometry::Screen2DRecord> records;
    platform::DrawState state;
    cc::geometry::CpuReason family{cc::geometry::CpuReason::none};
    cc::geometry::Screen2DClip clip{};
    bool hud_canvas{};
  };
  std::vector<Screen2DBatch> screen_2d_batches;
  bool gpu_screen_2d = false;
  bool screen_2d_fallback = false;
  bool screen_2d_strict_fail = false;
  std::vector<std::vector<uint32_t>> images;
  std::vector<ImageRecord> image_records;
  std::vector<int> released;
  bool gpu_ripple = false;
  bool ripple_preflight_throws = false;
  std::vector<sdlfe::MenuRipplePass> ripples;
  std::vector<char> order;
  bool supports_gpu_menu_ripple() const override { return gpu_ripple; }
  void prepare_menu_ripple() override {
      if (ripple_preflight_throws)
          throw std::runtime_error("Synthetic ripple preflight failure");
  }
  void apply_menu_ripple(const sdlfe::MenuRipplePass &pass) override {
      ripples.push_back(pass);
      order.push_back('r');
  }
  bool flushed = false;
  bool allocation_fails = false;
  unsigned hud_preflights = 0;
  void prepare_hud_textures(const std::vector<int32_t>& handles) override {
    ++hud_preflights;
    prepare_canvas_textures(handles);
  }
  bool preflight_throws = false;
  cc::geometry::Mode mode = cc::geometry::Mode::legacy;
  int x = 3, y = 4, w = 5, h = 6;
  bool ok() const override { return true; }
  cc::geometry::Mode geometry_mode() const override { return mode; }
  bool supports_gpu_screen_2d() const noexcept override { return gpu_screen_2d; }
  unsigned screen_2d_submissions{};
  cc::geometry::Screen2DSubmission submit_screen_2d(
      const cc::geometry::Screen2DRecord* records, std::size_t count,
      const platform::DrawState& state, cc::geometry::CpuReason family,
      const cc::geometry::Screen2DClip& clip = {}, bool hud_canvas = false) override {
    ++screen_2d_submissions;
    if (!gpu_screen_2d || (mode != cc::geometry::Mode::partial && mode != cc::geometry::Mode::gpu))
      return cc::geometry::Screen2DSubmission::unsupported;
    if (screen_2d_strict_fail && mode == cc::geometry::Mode::gpu)
      throw std::runtime_error(std::string("Strict GPU geometry: GPU 2D submission failed (reason=") +
                               cc::geometry::cpu_reason_name(family) + ", detail=buffer-full)");
    if (screen_2d_fallback)
      return cc::geometry::Screen2DSubmission::fallback;
    order.push_back('g');
    screen_2d_batches.push_back({{records, records + count}, state, family, clip, hud_canvas});
    return cc::geometry::Screen2DSubmission::submitted;
  }
  void capture_next(const char*) override {}
  void set_shape(const sdlfe::FrameShape*) override {}
  void flush() override { flushed = true; }
  void prepare_canvas_textures(const std::vector<int32_t>&) override {
    if (preflight_throws) throw std::runtime_error("Synthetic HUD preflight failure");
  }
  bool viewport(int* a, int* b, int* c, int* d) const override {
    *a = x;
    *b = y;
    *c = w;
    *d = h;
    return true;
  }
  void set_viewport(int a, int b, int c, int d) override {
    require(flushed, "HUD changed viewport before flushing world draws");
    x = a;
    y = b;
    w = c;
    h = d;
  }
  int32_t create_texture(int width, int height, const uint8_t* pixels, uint8_t) override {
    if (allocation_fails) return -1;
    std::vector<uint32_t> copy(size_t(width) * height);
    std::memcpy(copy.data(), pixels, copy.size() * 4);
    image_records.push_back({width, height, copy});
    last_upload = copy;
    images.push_back(std::move(copy));
    return int(images.size() - 1);
  }
  void release_texture(int32_t handle) override { released.push_back(handle); }
  // Only panel static and HD labels (#1415) refill textures here; other updates are mistakes.
  bool updates_allowed = false;
  unsigned updates = 0;
  std::vector<uint32_t> last_upload; // the newest pixels, from a create or an update
  void update_texture(int32_t handle, int width, int height, const uint8_t *pixels) override {
      if (!updates_allowed)
          throw std::runtime_error("Unexpected texture update");
      const auto &record = image_records.at(size_t(handle));
      require(record.width == width && record.height == height, "Texture update changed its size");
      last_upload.resize(size_t(width) * height);
      std::memcpy(last_upload.data(), pixels, last_upload.size() * 4);
      images.at(size_t(handle)) = last_upload;
      ++updates;
  }
  void clear(bool, uint8_t, uint8_t, uint8_t) override {}
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive primitive, const platform::TLVertex* vertices, int count,
            const platform::DrawState& state) override {
      order.push_back('d');
      draws.push_back({primitive, {vertices, vertices + count}, state});
  }
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void present() override {}
};
class GeometryObserver : public zrndr::DrawObserver {
  public:
    bool accept = true;
    unsigned pixels = 0, lines = 0, circles = 0;
    bool saw_dash = false;
    void image(const zimg::Texture *, int32_t, int32_t, uint16_t,
               const zrndr::BlitRect *) override {}
    void pixel(const uint16_t *, uint16_t) override { ++pixels; }
    void span(const uint16_t *, uint32_t, uint16_t) override {}
    void framebuffer_write(const void *, const char *) override {}
    bool line(int32_t, int32_t, int32_t, int32_t, uint16_t, const int32_t *,
              int32_t dash) override {
        ++lines;
        saw_dash = saw_dash || dash == 37;
        return accept;
    }
    bool circle(int32_t, int32_t, int32_t, uint16_t, const int32_t *) override {
        ++circles;
        return accept;
    }
};
// The geometry checks point the process-wide render target, coverage plane and draw observer at
// local buffers and change the FP rounding mode. A failing require() throws, so restore all of it
// on unwind too; otherwise later checks would run against freed buffers and fail for the wrong
// reason.
class RenderStateGuard {
  public:
    RenderStateGuard()
        : target_(zrndr::target2d()), cover_(zrndr::layer_cover()),
          observer_(zrndr::draw_observer()), rounding_(std::fegetround()) {}
    ~RenderStateGuard() {
        zrndr::set_draw_observer(observer_);
        zrndr::target2d() = target_;
        zrndr::layer_cover() = cover_;
        std::fesetround(rounding_);
    }
    RenderStateGuard(const RenderStateGuard &) = delete;
    RenderStateGuard &operator=(const RenderStateGuard &) = delete;

  private:
    zrndr::Target2D target_;
    std::remove_reference_t<decltype(zrndr::layer_cover())> cover_;
    zrndr::DrawObserver *observer_;
    int rounding_;
};
void geometry_canvas_checks() {
    const RenderStateGuard render_state;
    crt::PhotoFrameRandom random_scope;
    constexpr int width = 640, height = 480, pitch_pixels = 648;
    const size_t count = pitch_pixels * height;
    const auto saved_target = zrndr::target2d();
    const auto saved_cover = zrndr::layer_cover();
    const int32_t clip[4]{30, 25, 400, 350};
    const int32_t points[]{10, 20, 200, 130, 500, 410, 60, 70};
    auto paint = [&] {
        zrndr::line16(10, 15, 180, 42, 0xffff);
        zrndr::line16(600, 400, -20, 7, 0x07e0);
        zrndr::line16(91, 91, 91, 91, 0xf800);
        zrndr::line16_dashed(10, 100, 550, 250, 0x001f, 37);
        zrndr::line16_dashed(510, 470, 400, 3, 0xffe0, 7);
        zrndr::line16_clipped(clip, -40, 10, 500, 250, 0xffff);
        zrndr::line16_clipped(clip, -20, 10, -10, 300, 0x07e0);
        zrndr::line16_list(points, 3, clip, 0x7bef);
        zrndr::circle16(320, 240, 98, 0x07ff, nullptr);
        zrndr::circle16(29, 30, 43, 0xf81f, clip);
        zrndr::circle16(10, 10, 0, 0xffff, nullptr);
    };
    for (bool coverage : {false, true}) {
        std::vector<uint16_t> initial(count), initial_colours(count);
        std::vector<uint8_t> initial_alpha(count);
        for (size_t i = 0; i < count; ++i) {
            initial[i] = uint16_t(i * 17 + 0x1234);
            initial_colours[i] = uint16_t(i * 31);
            initial_alpha[i] = uint8_t(i % 254 + 1);
        }
        auto baseline = initial, baseline_colours = initial_colours;
        auto baseline_alpha = initial_alpha;
        auto target = [&](auto &pixels, auto &alpha, auto &colours) {
            zrndr::target2d() = {reinterpret_cast<uint8_t *>(pixels.data()), width, height,
                                 pitch_pixels * 2, 6};
            zrndr::layer_cover() = {coverage ? alpha.data() : nullptr, colours.data(), 0xf81f};
        };
        target(baseline, baseline_alpha, baseline_colours);
        paint();
        for (bool accept : {false, true}) {
            auto observed = initial, observed_colours = initial_colours;
            auto observed_alpha = initial_alpha;
            target(observed, observed_alpha, observed_colours);
            GeometryObserver observer;
            observer.accept = accept;
            zrndr::set_draw_observer(&observer);
            paint();
            zrndr::set_draw_observer(nullptr);
            require(std::memcmp(baseline.data(), observed.data(), count * sizeof(uint16_t)) == 0 &&
                        baseline_alpha == observed_alpha && baseline_colours == observed_colours,
                    "Geometry observation changed CPU canvas, pitch padding or layer coverage");
            require(observer.lines > 0 && observer.circles == 2 && observer.saw_dash &&
                        (accept ? observer.pixels == 0 : observer.pixels > 0),
                    "Geometry hooks lost primitives, dash parameter or pixel suppression");
            zrndr::set_draw_observer(&observer);
            const auto pixels_before = observer.pixels;
            zrndr::pixel16(2, 2, 0xffff);
            zrndr::set_draw_observer(nullptr);
            require(observer.pixels == pixels_before + 1,
                    "Geometry scope leaked pixel suppression");
        }
        // Final escaped/collapsed native line16_clipped endpoints must decline geometry without
        // suppressing native pixel notifications, and c0 & c1 rejects must never reach the hook.
        const int32_t edge_clip[4]{20, 20, 80, 70};
        auto edge_paint = [&] {
            zrndr::line16_clipped(edge_clip, 19, 25, 19, 65, 0xffff);
            zrndr::line16_clipped(edge_clip, 0, 19, 400, 24, 0x07e0);
            zrndr::line16_clipped(edge_clip, 15, 25, 25, 15, 0xf800);
        };
        auto edge_baseline = initial, edge_baseline_colours = initial_colours;
        auto edge_baseline_alpha = initial_alpha;
        target(edge_baseline, edge_baseline_alpha, edge_baseline_colours);
        edge_paint();
        auto edge_observed = initial, edge_observed_colours = initial_colours;
        auto edge_observed_alpha = initial_alpha;
        target(edge_observed, edge_observed_alpha, edge_observed_colours);
        GeometryObserver edge_observer;
        edge_observer.accept = true;
        zrndr::set_draw_observer(&edge_observer);
        edge_paint();
        zrndr::set_draw_observer(nullptr);
        require(std::memcmp(edge_baseline.data(), edge_observed.data(), count * sizeof(uint16_t)) ==
                        0 &&
                    edge_baseline_alpha == edge_observed_alpha &&
                    edge_baseline_colours == edge_observed_colours,
                "Escaped/collapsed line16_clipped changed CPU canvas or layer coverage");
        require(edge_observer.lines == 0 && edge_observer.pixels == 22,
                "Rejected, escaped or collapsed line16_clipped reached hook or suppressed pixels");
    }
    // Noisy interference must retain both its pixel notifications and its RNG consumption.
    std::vector<uint16_t> baseline(count), observed(count);
    auto noisy = [&](auto &pixels, zrndr::DrawObserver *observer) {
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(pixels.data()), width, height,
                             pitch_pixels * 2, 6};
        zrndr::layer_cover() = {};
        zrndr::set_draw_observer(observer);
        crt::msvc_srand(0x926);
        zrndr::line16_noisy(10, 30, 200, 150, 0xffff, .3f, clip);
        zrndr::circle16_noisy(320, 240, 35, 0x07e0, .3f, nullptr);
        zrndr::set_draw_observer(nullptr);
        return crt::msvc_rand_state();
    };
    GeometryObserver observer;
    const auto expected_random = noisy(baseline, nullptr);
    require(noisy(observed, &observer) == expected_random && baseline == observed &&
                observer.pixels > 0 && observer.lines == 0 && observer.circles == 0,
            "Noisy primitives entered geometry hooks or changed native pixels/RNG");
    zrndr::target2d() = saved_target;
    zrndr::layer_cover() = saved_cover;
}
void geometry_drawing_checks() {
    const RenderStateGuard render_state;
    constexpr int width = 120, height = 100;
    std::vector<uint16_t> canvas(width * height, 0xf81f);
    const auto saved_target = zrndr::target2d();
    Recorder recorder;
    sdlfe::HudOptions options;
    options.mode = "core-critical";
    options.text = false;
    sdlfe::GpuHud hud(recorder, options);
    auto begin = [&] {
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(canvas.data()), width, height, width * 2,
                             6};
        hud.begin(canvas.data(), width, height, width * 2, 300);
    };
    const int32_t clip[4]{20, 20, 80, 70};
    begin();
    zrndr::line16_clipped(clip, 10, 35, 75, 60, 0xffff);
    zrndr::circle16(75, 50, 20, 0x07e0, clip);
    require(hud.frame_stats().lines == 1 && hud.frame_stats().circles == 1 &&
                hud.frame_stats().points == 0 && hud.finish(),
            "Line/circle hooks did not replace point quads");
    bool transparent = false, opaque = false, fractional = false, saw_fan = false;
    for (const auto &draw : recorder.draws) {
        require((draw.primitive == platform::Primitive::kStrip ||
                 draw.primitive == platform::Primitive::kFan) &&
                    draw.state.texture == -1 && draw.state.blend,
                "Geometry did not use blended untextured strips or fans");
        saw_fan = saw_fan || draw.primitive == platform::Primitive::kFan;
        require(draw.vertices.size() >= 3, "Geometry emitted a degenerate draw");
        for (const auto &vertex : draw.vertices) {
            require(vertex.sx >= 20 && vertex.sx <= 81 && vertex.sy >= 20 && vertex.sy <= 71,
                    "Geometry escaped the inclusive clip");
            const auto alpha = vertex.diffuse >> 24;
            transparent = transparent || alpha == 0;
            opaque = opaque || alpha == 255;
            fractional = fractional || (alpha > 0 && alpha < 255);
        }
    }
    require(transparent && opaque && fractional && saw_fan,
            "Core/feather alpha, clipping interpolation or fan emission lost");

    // Standalone unclipped circle: exact 3 rings, 64 segments (130 vertices per ring),
    // radial distances, alpha and exact cardinal bbox.
    recorder.draws.clear();
    begin();
    zrndr::circle16(50, 50, 12, 0x07e0, nullptr);
    require(hud.frame_stats().circles == 1 && hud.frame_stats().lines == 0 &&
                hud.frame_stats().points == 0 && hud.finish() && recorder.draws.size() == 3,
            "Standalone unclipped circle did not emit three rings");
    {
        constexpr int expected_segments = 64;
        constexpr size_t expected_vertices = size_t(expected_segments + 1) * 2;
        const float feather = 1.f / 3.f;
        const float inner = 11.5f, outer = 12.5f, feather_outer = outer + feather;
        const float expected_inner[3]{inner, inner - feather, outer};
        const float expected_outer[3]{outer, inner, feather_outer};
        const uint32_t expected_alpha_in[3]{255u, 0u, 255u};
        const uint32_t expected_alpha_out[3]{255u, 255u, 0u};
        float min_x = 120.f, max_x = 0.f, min_y = 100.f, max_y = 0.f;
        for (size_t ring = 0; ring < 3; ++ring) {
            const auto &draw = recorder.draws[ring];
            require(draw.primitive == platform::Primitive::kStrip &&
                        draw.vertices.size() == expected_vertices,
                    "Unclipped circle ring primitive or vertex count changed");
            for (size_t i = 0; i < draw.vertices.size(); ++i) {
                const auto &v = draw.vertices[i];
                const float dist = std::hypot(v.sx - 50.5f, v.sy - 50.5f);
                const float target_r = (i & 1) ? expected_outer[ring] : expected_inner[ring];
                const uint32_t target_a = (i & 1) ? expected_alpha_out[ring] : expected_alpha_in[ring];
                require(std::abs(dist - target_r) < .001f && (v.diffuse >> 24) == target_a &&
                            (v.diffuse & 0xffffffu) == 0x0000ff00u,
                        "Unclipped circle ring radius, alpha or green channel changed");
                min_x = std::min(min_x, v.sx);
                max_x = std::max(max_x, v.sx);
                min_y = std::min(min_y, v.sy);
                max_y = std::max(max_y, v.sy);
            }
        }
        require(std::abs(min_x - (50.5f - feather_outer)) < .001f &&
                    std::abs(max_x - (50.5f + feather_outer)) < .001f &&
                    std::abs(min_y - (50.5f - feather_outer)) < .001f &&
                    std::abs(max_y - (50.5f + feather_outer)) < .001f,
                "Unclipped circle exact cardinal bounding box changed");
    }
    // Radius-1 circle at 1x density exercises the inner feather clamp at 0 and exact 16-segment
    // (34 vertices/ring) cardinal bbox 48..53 around 50.5 +/- 2.5.
    recorder.draws.clear();
    zrndr::target2d() = {reinterpret_cast<uint8_t *>(canvas.data()), width, height, width * 2, 6};
    hud.begin(canvas.data(), width, height, width * 2, height);
    zrndr::circle16(50, 50, 1, 0x07e0, nullptr);
    require(hud.frame_stats().circles == 1 && hud.frame_stats().points == 0 && hud.finish() &&
                recorder.draws.size() == 3,
            "Radius-1 circle did not emit three rings");
    {
        constexpr size_t r1_expected_vertices = size_t(16 + 1) * 2;
        float r1_min_x = 120.f, r1_max_x = 0.f, r1_min_y = 100.f, r1_max_y = 0.f;
        for (size_t ring = 0; ring < 3; ++ring) {
            const auto &draw = recorder.draws[ring];
            require(draw.primitive == platform::Primitive::kStrip &&
                        draw.vertices.size() == r1_expected_vertices,
                    "Radius-1 circle ring primitive or vertex count changed");
            for (const auto &v : draw.vertices) {
                r1_min_x = std::min(r1_min_x, v.sx);
                r1_max_x = std::max(r1_max_x, v.sx);
                r1_min_y = std::min(r1_min_y, v.sy);
                r1_max_y = std::max(r1_max_y, v.sy);
            }
        }
        require(std::abs(r1_min_x - 48.f) < .001f && std::abs(r1_max_x - 53.f) < .001f &&
                    std::abs(r1_min_y - 48.f) < .001f && std::abs(r1_max_y - 53.f) < .001f,
                "Radius-1 circle exact cardinal bounding box changed");
        for (size_t i = 0; i < recorder.draws[1].vertices.size(); i += 2) {
            const auto &v = recorder.draws[1].vertices[i];
            require(std::abs(v.sx - 50.5f) < .001f && std::abs(v.sy - 50.5f) < .001f &&
                        (v.diffuse >> 24) == 0u,
                    "Radius-1 inner feather did not clamp cleanly to center");
        }
    }

    // Red (0xf800) and blue (0x001f) diffuse RGB channel checks.
    recorder.draws.clear();
    begin();
    zrndr::line16(10, 20, 40, 20, 0xf800);
    require(hud.finish() && recorder.draws.size() == 2, "Red line did not submit");
    for (const auto &draw : recorder.draws)
        for (const auto &v : draw.vertices)
            require((v.diffuse & 0xffffffu) == 0x00ff0000u, "Red line RGB channels swapped");
    recorder.draws.clear();
    begin();
    zrndr::circle16(50, 50, 8, 0x001f, nullptr);
    require(hud.finish() && recorder.draws.size() == 3, "Blue circle did not submit");
    for (const auto &draw : recorder.draws)
        for (const auto &v : draw.vertices)
            require((v.diffuse & 0xffffffu) == 0x000000ffu, "Blue circle RGB channels swapped");

    begin();
    require(hud.line(10, 10, 30, 10, 0xffff, nullptr, 0), "Horizontal line was rejected");
    require(hud.finish(), "Horizontal line did not submit");
    float top = 100, bottom = 0, left = 120, right = 0;
    // Only this frame's last two commands: opaque core then its perimeter feather.
    for (size_t i = recorder.draws.size() - 2; i < recorder.draws.size(); ++i)
        for (const auto &vertex : recorder.draws[i].vertices) {
            top = std::min(top, vertex.sy);
            bottom = std::max(bottom, vertex.sy);
            left = std::min(left, vertex.sx);
            right = std::max(right, vertex.sx);
        }
    require(std::abs(top - (10.f - 1.f / 3)) < .0001f &&
                std::abs(bottom - (11.f + 1.f / 3)) < .0001f &&
                std::abs(left - (10.f - 1.f / 3)) < .0001f &&
                std::abs(right - (31.f + 1.f / 3)) < .0001f,
            "Line width, pixel-centre endpoints or physical feather width changed");

    // #1156: a scoped offset moves each end by its own part of a canvas pixel, and ends with its scope.
    const auto line_bounds = [&](const zrndr::DrawOffset &offset) {
        recorder.draws.clear();
        begin();
        {
            const zrndr::ScopedDrawOffset scope(offset);
            require(hud.line(10, 10, 30, 10, 0xffff, nullptr, 0), "Offset line was rejected");
        }
        require(hud.finish(), "Offset line did not submit");
        float min_x = 120, max_x = 0;
        for (const auto &draw : recorder.draws)
            for (const auto &vertex : draw.vertices) {
                min_x = std::min(min_x, vertex.sx);
                max_x = std::max(max_x, vertex.sx);
            }
        return std::pair(min_x, max_x);
    };
    const auto whole = line_bounds({});
    const auto shifted = line_bounds({.25f, 0.f, .75f, 0.f});
    require(std::abs(shifted.first - whole.first - .25f) < .0001f &&
                std::abs(shifted.second - whole.second - .75f) < .0001f,
            "A line's offset did not move its ends");
    require(zrndr::draw_offset().x == 0.f && zrndr::draw_offset().end_x == 0.f,
            "A line's offset outlived its scope");

    // Tiny/minimized output heights must clamp output_pixel_width_ to <= 1 logical pixel.
    for (int small_output : {50, 1}) {
        recorder.draws.clear();
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(canvas.data()), width, height, width * 2,
                             6};
        hud.begin(canvas.data(), width, height, width * 2, small_output);
        require(hud.line(10, 10, 30, 10, 0xffff, nullptr, 0) && hud.finish(),
                "Small-output line failed");
        float s_top = 100, s_bottom = 0, s_left = 120, s_right = 0;
        for (const auto &draw : recorder.draws)
            for (const auto &v : draw.vertices) {
                s_top = std::min(s_top, v.sy);
                s_bottom = std::max(s_bottom, v.sy);
                s_left = std::min(s_left, v.sx);
                s_right = std::max(s_right, v.sx);
            }
        require(std::abs(s_top - 9.f) < .0001f && std::abs(s_bottom - 12.f) < .0001f &&
                    std::abs(s_left - 9.f) < .0001f && std::abs(s_right - 32.f) < .0001f,
                "Small output_height inflated stroke feather past 1 logical pixel");
    }

    // End-to-end fallback checks through zrndr::line16/circle16 + hud.finish().
    recorder.draws.clear();
    begin();
    zrndr::line16(10, 10, 30, 10, 0xf81f);
    require(!hud.finish() && hud.frame_stats().fallback && hud.frame_stats().lines == 0 &&
                recorder.draws.empty(),
            "Layer-erase line16 did not trigger native fallback");
    recorder.draws.clear();
    begin();
    zrndr::circle16(50, 50, 8, 0xf81f, nullptr);
    require(!hud.finish() && hud.frame_stats().fallback && hud.frame_stats().circles == 0 &&
                recorder.draws.empty(),
            "Layer-erase circle16 did not trigger native fallback");
    recorder.draws.clear();
    begin();
    zrndr::target2d().format = 5;
    zrndr::line16(10, 10, 30, 10, 0xffff);
    require(!hud.finish() && hud.frame_stats().fallback && hud.frame_stats().lines == 0 &&
                recorder.draws.empty(),
            "RGB555 line16 did not trigger native fallback");
    recorder.draws.clear();
    begin();
    zrndr::target2d().format = 5;
    zrndr::circle16(50, 50, 8, 0x07e0, nullptr);
    require(!hud.finish() && hud.frame_stats().fallback && hud.frame_stats().circles == 0 &&
                recorder.draws.empty(),
            "RGB555 circle16 did not trigger native fallback");
    recorder.draws.clear();
    begin();
    zrndr::line16(30, 30, 30, 30, 0xffff);
    require(hud.frame_stats().lines == 0 && hud.frame_stats().points == 1 && hud.finish() &&
                recorder.draws.size() == 1 && recorder.draws[0].vertices.size() == 4,
            "Zero-length line16 did not emit a single point quad");
    // Accepted strokes followed by a later framebuffer_write discard GPU draws while keeping CPU
    // canvas and layer coverage byte-identical to no observer.
    {
        const auto saved_cover = zrndr::layer_cover();
        std::vector<uint16_t> init_px(width * height, 0x1234), init_col(width * height, 0x5678);
        std::vector<uint8_t> init_alpha(width * height, 0x40);
        auto base_px = init_px, base_col = init_col;
        auto base_alpha = init_alpha;
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(base_px.data()), width, height, width * 2,
                             6};
        zrndr::layer_cover() = {base_alpha.data(), base_col.data(), 0xf81f};
        zrndr::line16(10, 10, 60, 40, 0xffff);
        zrndr::circle16(50, 50, 12, 0x07e0, nullptr);
        auto obs_px = init_px, obs_col = init_col;
        auto obs_alpha = init_alpha;
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(obs_px.data()), width, height, width * 2,
                             6};
        zrndr::layer_cover() = {obs_alpha.data(), obs_col.data(), 0xf81f};
        recorder.draws.clear();
        hud.begin(obs_px.data(), width, height, width * 2, 300);
        zrndr::line16(10, 10, 60, 40, 0xffff);
        zrndr::circle16(50, 50, 12, 0x07e0, nullptr);
        zrndr::observe_framebuffer_write(obs_px.data(), "late write after stroke");
        require(!hud.finish() && hud.frame_stats().fallback && recorder.draws.empty() &&
                    obs_px == base_px && obs_alpha == base_alpha && obs_col == base_col,
                "Late framebuffer_write after accepted stroke did not discard draws cleanly");
        zrndr::layer_cover() = saved_cover;
    }

    // FP state preservation around circle16 and clipped line16_clipped (exact arithmetic clip).
    {
        const int saved_round = std::fegetround();
        auto run_fp_fixture = [&](bool observe) {
            std::feclearexcept(FE_ALL_EXCEPT);
            std::fesetround(FE_DOWNWARD);
            std::feraiseexcept(FE_INVALID);
            if (observe)
                begin();
            else
                zrndr::target2d() = {reinterpret_cast<uint8_t *>(canvas.data()), width, height,
                                     width * 2, 6};
            zrndr::line16_clipped(clip, 10, 40, 90, 40, 0xffff);
            zrndr::circle16(75, 50, 20, 0x07e0, clip);
            zrndr::circle16(50, 50, 10, 0x07e0, nullptr);
            if (observe)
                require(hud.finish(), "FP fixture did not submit");
            const std::array<int, 2> state{std::fegetround(), std::fetestexcept(FE_ALL_EXCEPT)};
            std::feclearexcept(FE_ALL_EXCEPT);
            std::fesetround(saved_round);
            return state;
        };
        const auto native_fp = run_fp_fixture(false);
        const auto gpu_fp = run_fp_fixture(true);
        require(native_fp[0] == FE_DOWNWARD && (native_fp[1] & FE_INVALID) != 0 &&
                    gpu_fp == native_fp,
                "circle16 or clipped line16_clipped polluted native FP state");
    }

    // line16_clipped native fidelity: double-clip, escape, collapse, full reject, large coords.
    recorder.draws.clear();
    begin();
    zrndr::line16_clipped(clip, 1, 18, 101, 23, 0xffff);
    require(hud.frame_stats().lines == 1 && hud.frame_stats().points == 0 && hud.finish() &&
                !recorder.draws.empty(),
            "Double-clipped line16_clipped was not accepted");
    {
        float core_min_x = 120.f, core_max_x = 0.f;
        for (const auto &draw : recorder.draws)
            for (const auto &v : draw.vertices)
                if ((v.diffuse >> 24) == 255u) {
                    core_min_x = std::min(core_min_x, v.sx);
                    core_max_x = std::max(core_max_x, v.sx);
                }
        require(core_min_x >= 59.5f && core_min_x <= 60.5f && core_max_x >= 80.5f &&
                    core_max_x <= 81.f,
                "Double-clipped line16_clipped diverged from native (60,20)->(80,22)");
    }
    recorder.draws.clear();
    begin();
    zrndr::line16_clipped(clip, 0, 19, 400, 24, 0xffff);
    require(hud.frame_stats().lines == 0 && hud.frame_stats().points == 21 && hud.finish(),
            "Escaped line16_clipped (100,20)->(80,20) did not decline to native pixels");
    recorder.draws.clear();
    begin();
    zrndr::line16_clipped(clip, 15, 25, 25, 15, 0xffff);
    require(hud.frame_stats().lines == 0 && hud.frame_stats().points == 1 && hud.finish(),
            "Collapsed line16_clipped (20,20) did not decline to a native pixel quad");
    recorder.draws.clear();
    begin();
    zrndr::line16_clipped(clip, 19, 25, 19, 65, 0xffff);
    require(hud.frame_stats().lines == 0 && hud.frame_stats().points == 0 && !hud.finish() &&
                recorder.draws.empty(),
            "Rejected c0 & c1 line16_clipped emitted geometry or counters");
    recorder.draws.clear();
    begin();
    zrndr::line16_clipped(clip, -100000, 40, 100000, 40, 0xffff);
    require(hud.frame_stats().lines == 1 && hud.frame_stats().points == 0 && hud.finish(),
            "Very large line16_clipped endpoints did not clip into valid geometry");

    // Off-clip, off-target and core-empty corner misses must emit no meshes/feathers/counters.
    // line16(-3, 1, 1, -3) has centreline x + y = -1 after +0.5 offsets; its 0.5-width core
    // reaches x + y = -1 + 0.5*sqrt(2) < 0 (missing the target) while its 1/3 feather reaches > 0.
    recorder.draws.clear();
    begin();
    zrndr::line16(-1, 10, -1, 100, 0xffff);
    zrndr::circle16(100, 50, 19, 0x07e0, clip);
    zrndr::line16(-3, 1, 1, -3, 0xffff);
    zrndr::circle16(12, 12, 10, 0x07e0, clip);
    require(hud.frame_stats().lines == 0 && hud.frame_stats().circles == 0 &&
                hud.frame_stats().points == 0 && !hud.finish() && recorder.draws.empty(),
            "Off-clip or core-empty corner-miss shapes emitted ghost feathers or counters");

    // Rejection matrix including width, height and pitch target mismatches.
    const int32_t valid_list[]{10, 10, 30, 10, 30, 30};
    for (int rejection = 0; rejection < 12; ++rejection) {
        begin();
        uint16_t colour = 0xffff;
        if (rejection == 0)
            colour = 0xf81f;
        if (rejection == 1)
            zrndr::observe_framebuffer_write(canvas.data(), "geometry fixture");
        if (rejection == 2)
            zrndr::target2d().format = 5;
        if (rejection == 3)
            zrndr::target2d().base += 2;
        if (rejection == 4) {
            hud.cancel();
            require(hud.begin_observation(canvas.data(), width, height, width * 2, 300),
                    "Geometry observation fixture failed");
        }
        if (rejection == 5) {
            hud.cancel();
            require(hud.begin_menu(canvas.data(), width, height, width * 2, 300),
                    "Geometry menu fixture failed");
        }
        int end = 30, radius = 10;
        if (rejection == 6) {
            end = 10;
            radius = 0;
        }
        if (rejection == 7) {
            end = INT32_MAX;
            radius = INT32_MAX;
        }
        const int32_t empty_clip[4]{50, 50, 49, 49};
        const int32_t full_clip[4]{0, 0, width - 1, height - 1};
        const auto *bounds = rejection == 8 ? empty_clip : nullptr;
        if (rejection == 9)
            zrndr::target2d().width -= 1;
        if (rejection == 10)
            zrndr::target2d().height -= 1;
        if (rejection == 11)
            zrndr::target2d().pitch += 2;
        require(!hud.line(10, 10, end, rejection == 6 ? 10 : 30, colour, bounds, 0) &&
                    !hud.circle(20, 20, radius, colour, bounds),
                "Geometry accepted a fallback mode, other target or invalid input");
        if (rejection != 6 && rejection != 7) {
            require(!hud.line_list(valid_list, 2, rejection == 8 ? empty_clip : full_clip, colour),
                    "Polyline accepted a fallback mode, mismatched target or invalid clip");
        }
        hud.cancel();
    }
    begin();
    zrndr::line16_dashed(10, 10, 80, 30, 0xffff, 7);
    require(hud.frame_stats().lines == 0 && hud.frame_stats().points > 0 && hud.finish(),
            "Dashed-line fallback did not retain its pixel path");

    // Mixing accepted strokes (both strip and clipped fan) with pixel16 and line16_dashed in one
    // frame must preserve draw ordering, valid ranges and CPU shadow identity.
    for (bool clipped_stroke : {false, true}) {
        std::vector<uint16_t> base_px(width * height, 0xf81f), obs_px(width * height, 0xf81f);
        auto mix_paint = [&] {
            if (clipped_stroke)
                zrndr::circle16(75, 50, 20, 0x07e0, clip);
            else
                zrndr::line16(10, 10, 40, 10, 0xffff);
            zrndr::pixel16(5, 5, 0xf800);
            zrndr::line16_dashed(10, 80, 50, 80, 0x001f, 5);
        };
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(base_px.data()), width, height, width * 2,
                             6};
        mix_paint();
        recorder.draws.clear();
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(obs_px.data()), width, height, width * 2,
                             6};
        hud.begin(obs_px.data(), width, height, width * 2, 300);
        mix_paint();
        require((clipped_stroke ? hud.frame_stats().circles == 1 : hud.frame_stats().lines == 1) &&
                    hud.frame_stats().points > 1 && hud.finish() && obs_px == base_px,
                "Mixed stroke + pixel/dashed frame lost stats or changed CPU canvas");
        require(!recorder.draws.empty() &&
                    recorder.draws.back().primitive == platform::Primitive::kStrip,
                "Trailing pixel/dashed draws lost ordering after stroke");
        if (clipped_stroke) {
            require(recorder.draws.front().primitive == platform::Primitive::kFan,
                    "Clipped circle did not precede trailing pixel strip");
        }
        for (const auto &draw : recorder.draws)
            require(draw.vertices.size() >= 3, "Mixed frame emitted empty/degenerate vertex range");
    }

    // line16_list through GpuHud: joined polyline with shared miter vertices, plus atomic
    // per-segment fallback when any segment clips or has an acute turn.
    {
        const int32_t bracket[]{30, 30, 50, 30, 50, 50, 30, 50};
        std::vector<uint16_t> base_px(width * height, 0xf81f), obs_px(width * height, 0xf81f);
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(base_px.data()), width, height, width * 2,
                             6};
        zrndr::line16_list(bracket, 3, clip, 0xffff);
        recorder.draws.clear();
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(obs_px.data()), width, height, width * 2,
                             6};
        hud.begin(obs_px.data(), width, height, width * 2, 300);
        zrndr::line16_list(bracket, 3, clip, 0xffff);
        require(hud.frame_stats().lines == 3 && hud.frame_stats().points == 0 && hud.finish() &&
                    obs_px == base_px && recorder.draws.size() == 2,
                "Unclipped line16_list did not emit a single joined polyline");
        const auto &core = recorder.draws[0];
        const auto &feather = recorder.draws[1];
        require(core.primitive == platform::Primitive::kStrip && core.vertices.size() == 8 &&
                    feather.primitive == platform::Primitive::kStrip &&
                    feather.vertices.size() == 18,
                "Polyline core/feather vertex counts changed");
        // Verify exact miter join at (50, 30) and (50, 50) (shared edge, no cap overlap).
        require(std::abs(core.vertices[2].sx - 50.f) < .001f &&
                    std::abs(core.vertices[2].sy - 31.f) < .001f &&
                    std::abs(core.vertices[3].sx - 51.f) < .001f &&
                    std::abs(core.vertices[3].sy - 30.f) < .001f &&
                    std::abs(core.vertices[4].sx - 50.f) < .001f &&
                    std::abs(core.vertices[4].sy - 50.f) < .001f &&
                    std::abs(core.vertices[5].sx - 51.f) < .001f &&
                    std::abs(core.vertices[5].sy - 51.f) < .001f,
                "Polyline joint vertices did not share mitered corners");

        // Straight collinear open polyline keeps 2 commands and shares the middle joint.
        const int32_t collinear[]{30, 40, 45, 40, 60, 40};
        base_px.assign(width * height, 0xf81f);
        obs_px.assign(width * height, 0xf81f);
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(base_px.data()), width, height, width * 2,
                             6};
        zrndr::line16_list(collinear, 2, clip, 0xffff);
        recorder.draws.clear();
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(obs_px.data()), width, height, width * 2,
                             6};
        hud.begin(obs_px.data(), width, height, width * 2, 300);
        zrndr::line16_list(collinear, 2, clip, 0xffff);
        require(hud.frame_stats().lines == 2 && hud.frame_stats().points == 0 && hud.finish() &&
                    obs_px == base_px && recorder.draws.size() == 2 &&
                    recorder.draws[0].primitive == platform::Primitive::kStrip &&
                    recorder.draws[0].vertices.size() == 6 &&
                    recorder.draws[1].primitive == platform::Primitive::kStrip &&
                    recorder.draws[1].vertices.size() == 14 &&
                    std::abs(recorder.draws[0].vertices[2].sx - 45.5f) < .001f &&
                    std::abs(recorder.draws[0].vertices[2].sy - 41.f) < .001f &&
                    std::abs(recorder.draws[0].vertices[3].sx - 45.5f) < .001f &&
                    std::abs(recorder.draws[0].vertices[3].sy - 40.f) < .001f,
                "Collinear open line16_list did not emit a 2-command joined strip");

        // Closed square polyline: 3 commands (closed core + pos/neg closed feather strips, 10
        // vertices each), shared seam vertices, no end-cap overlaps, CPU/coverage byte identity.
        {
            const auto saved_cover = zrndr::layer_cover();
            const int32_t square[]{30, 30, 50, 30, 50, 50, 30, 50, 30, 30};
            std::vector<uint16_t> sq_base_px(width * height, 0x1234),
                sq_obs_px(width * height, 0x1234);
            std::vector<uint16_t> sq_base_col(width * height, 0x5678),
                sq_obs_col(width * height, 0x5678);
            std::vector<uint8_t> sq_base_alpha(width * height, 0x40),
                sq_obs_alpha(width * height, 0x40);
            zrndr::target2d() = {reinterpret_cast<uint8_t *>(sq_base_px.data()), width, height,
                                 width * 2, 6};
            zrndr::layer_cover() = {sq_base_alpha.data(), sq_base_col.data(), 0xf81f};
            zrndr::line16_list(square, 4, clip, 0xffff);
            recorder.draws.clear();
            zrndr::target2d() = {reinterpret_cast<uint8_t *>(sq_obs_px.data()), width, height,
                                 width * 2, 6};
            zrndr::layer_cover() = {sq_obs_alpha.data(), sq_obs_col.data(), 0xf81f};
            hud.begin(sq_obs_px.data(), width, height, width * 2, 300);
            zrndr::line16_list(square, 4, clip, 0xffff);
            const bool submitted = hud.finish();
            zrndr::layer_cover() = saved_cover;
            require(submitted && hud.frame_stats().lines == 4 && hud.frame_stats().points == 0 &&
                        sq_obs_px == sq_base_px && sq_obs_alpha == sq_base_alpha &&
                        sq_obs_col == sq_base_col && recorder.draws.size() == 3,
                    "Closed square line16_list did not emit 3 commands or changed CPU/coverage");
            for (size_t d = 0; d < 3; ++d) {
                const auto &draw = recorder.draws[d];
                require(draw.primitive == platform::Primitive::kStrip &&
                            draw.vertices.size() == 10,
                        "Closed square strip primitive or vertex count changed");
                // Exact seam closure: final vertex pair reuses first vertex pair identically.
                require(draw.vertices[0].sx == draw.vertices[8].sx &&
                            draw.vertices[0].sy == draw.vertices[8].sy &&
                            draw.vertices[0].diffuse == draw.vertices[8].diffuse &&
                            draw.vertices[1].sx == draw.vertices[9].sx &&
                            draw.vertices[1].sy == draw.vertices[9].sy &&
                            draw.vertices[1].diffuse == draw.vertices[9].diffuse,
                        "Closed square strip did not reuse identical seam vertices at closure");
            }
            const auto &sq_core = recorder.draws[0];
            const auto &sq_pos_feather = recorder.draws[1];
            const auto &sq_neg_feather = recorder.draws[2];
            // Mitered corners at all 4 joints (no end-cap extension past [30, 51]).
            require(std::abs(sq_core.vertices[0].sx - 31.f) < .001f &&
                        std::abs(sq_core.vertices[0].sy - 31.f) < .001f &&
                        std::abs(sq_core.vertices[1].sx - 30.f) < .001f &&
                        std::abs(sq_core.vertices[1].sy - 30.f) < .001f &&
                        std::abs(sq_core.vertices[2].sx - 50.f) < .001f &&
                        std::abs(sq_core.vertices[2].sy - 31.f) < .001f &&
                        std::abs(sq_core.vertices[3].sx - 51.f) < .001f &&
                        std::abs(sq_core.vertices[3].sy - 30.f) < .001f &&
                        std::abs(sq_core.vertices[4].sx - 50.f) < .001f &&
                        std::abs(sq_core.vertices[4].sy - 50.f) < .001f &&
                        std::abs(sq_core.vertices[5].sx - 51.f) < .001f &&
                        std::abs(sq_core.vertices[5].sy - 51.f) < .001f &&
                        std::abs(sq_core.vertices[6].sx - 31.f) < .001f &&
                        std::abs(sq_core.vertices[6].sy - 50.f) < .001f &&
                        std::abs(sq_core.vertices[7].sx - 30.f) < .001f &&
                        std::abs(sq_core.vertices[7].sy - 51.f) < .001f,
                    "Closed square core corners were not cleanly mitered");
            // Positive-side feather stays inside [31, 50]; negative-side feather stays on the
            // exterior with alternating opaque/transparent alpha and no cap overlaps.
            for (size_t i = 0; i < 10; ++i) {
                const uint32_t expected_alpha = (i & 1) ? 0u : 255u;
                require((sq_core.vertices[i].diffuse >> 24) == 255u &&
                            (sq_pos_feather.vertices[i].diffuse >> 24) == expected_alpha &&
                            (sq_neg_feather.vertices[i].diffuse >> 24) == expected_alpha,
                        "Closed square core/feather alpha layout changed");
                require(sq_pos_feather.vertices[i].sx >= 31.f - .001f &&
                            sq_pos_feather.vertices[i].sx <= 50.f + .001f &&
                            sq_pos_feather.vertices[i].sy >= 31.f - .001f &&
                            sq_pos_feather.vertices[i].sy <= 50.f + .001f,
                        "Closed square inner feather escaped interior ring");
                require(sq_neg_feather.vertices[i].sx >= 30.f - 1.f / 3.f - .001f &&
                            sq_neg_feather.vertices[i].sx <= 51.f + 1.f / 3.f + .001f &&
                            sq_neg_feather.vertices[i].sy >= 30.f - 1.f / 3.f - .001f &&
                            sq_neg_feather.vertices[i].sy <= 51.f + 1.f / 3.f + .001f,
                        "Closed square outer feather escaped exterior ring");
            }
        }

        // Clipped segment in list declines whole polyline atomically and falls back per-segment.
        const int32_t clipped_list[]{30, 30, 50, 30, 95, 30, 95, 50};
        base_px.assign(width * height, 0xf81f);
        obs_px.assign(width * height, 0xf81f);
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(base_px.data()), width, height, width * 2,
                             6};
        zrndr::line16_list(clipped_list, 3, clip, 0xffff);
        recorder.draws.clear();
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(obs_px.data()), width, height, width * 2,
                             6};
        hud.begin(obs_px.data(), width, height, width * 2, 300);
        zrndr::line16_list(clipped_list, 3, clip, 0xffff);
        require(hud.frame_stats().lines == 2 && hud.frame_stats().points == 0 && hud.finish() &&
                    obs_px == base_px && recorder.draws.size() >= 4,
                "Clipped line16_list did not fall back atomically to per-segment hooks");

        // Acute hairpin turn declines whole polyline atomically and falls back per-segment.
        const int32_t hairpin[]{30, 30, 60, 30, 35, 35};
        base_px.assign(width * height, 0xf81f);
        obs_px.assign(width * height, 0xf81f);
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(base_px.data()), width, height, width * 2,
                             6};
        zrndr::line16_list(hairpin, 2, clip, 0xffff);
        recorder.draws.clear();
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(obs_px.data()), width, height, width * 2,
                             6};
        hud.begin(obs_px.data(), width, height, width * 2, 300);
        zrndr::line16_list(hairpin, 2, clip, 0xffff);
        require(hud.frame_stats().lines == 2 && hud.frame_stats().points == 0 && hud.finish() &&
                    obs_px == base_px && recorder.draws.size() == 4,
                "Acute hairpin line16_list did not fall back atomically to per-segment hooks");
    }

    // Frame stroke vertex budget decline and reset across begin/cancel.
    {
        recorder.draws.clear();
        begin();
        uint64_t accepted = 0;
        for (int i = 0; i < 200; ++i) {
            zrndr::circle16(50, 50, 40, 0x07e0, nullptr);
            if (hud.frame_stats().points > 0)
                break;
            ++accepted;
            require(hud.frame_stats().circles == accepted,
                    "Accepted circle count drifted before budget exhaustion");
        }
        require(accepted > 0 && accepted < 200 && hud.frame_stats().circles == accepted &&
                    hud.frame_stats().points > 0 && hud.finish(),
                "Frame stroke vertex budget did not decline atomically to native pixels");
        // Next frame resets budget.
        recorder.draws.clear();
        begin();
        zrndr::circle16(50, 50, 40, 0x07e0, nullptr);
        require(hud.frame_stats().circles == 1 && hud.frame_stats().points == 0 && hud.finish(),
                "Frame stroke budget did not reset on begin");
        // Cancel also resets budget.
        begin();
        for (int i = 0; i < int(accepted) + 1; ++i)
            zrndr::circle16(50, 50, 40, 0x07e0, nullptr);
        require(hud.frame_stats().points > 0, "Cancel budget fixture did not exhaust budget");
        hud.cancel();
        recorder.draws.clear();
        begin();
        zrndr::circle16(50, 50, 40, 0x07e0, nullptr);
        require(hud.frame_stats().circles == 1 && hud.frame_stats().points == 0 && hud.finish(),
                "Frame stroke budget did not reset on cancel");
    }

    hud.cancel();
    zrndr::target2d() = saved_target;
}

void menu_ripple_checks() {
    constexpr int width = 120, height = 100, pitch_pixels = 128;
    sdlfe::HudOptions options;
    options.mode = "core-critical";
    std::vector<uint16_t> initial(pitch_pixels * height);
    for (size_t i = 0; i < initial.size(); ++i)
        initial[i] = uint16_t(i * 17 + 0x1234);
    const int32_t clip[4]{0, 1, 110, 95};
    uint16_t button_pixel = 0xffff;
    zimg::Texture button{};
    button.width = button.width_again = button.height = 1;
    button.pixels = &button_pixel;
    button.flags = zimg::kTwoBytes;
    for (bool gpu : {false, true}) {
        for (bool clipped : {false, true}) {
            auto baseline = initial, shadow = initial;
            const auto *rect = clipped ? clip : nullptr;
            const int x = clipped ? 2 : 65, y = clipped ? 2 : 50;
            auto run = [&](std::vector<uint16_t> &pixels) {
                zrndr::target2d() = {reinterpret_cast<uint8_t *>(pixels.data()), uint32_t(width),
                                     uint32_t(height), uint32_t(pitch_pixels * 2), 6};
                zrndr::set_finish_target(pixels.data(), width, height, pitch_pixels * 2);
                zrndr::ripple_state().scratch.assign(width * height, 0x7bef);
                zrndr::ripple(x, y, 5, 40, 3, 4.f, .5f, rect, zrndr::X87::k24);
            };
            run(baseline);
            const auto expected_scratch = zrndr::ripple_state().scratch;
            Recorder recorder;
            recorder.gpu_ripple = gpu;
            sdlfe::GpuHud hud(recorder, options);
            zrndr::target2d() = {reinterpret_cast<uint8_t *>(shadow.data()), width, height,
                                 pitch_pixels * 2, 6};
            require(hud.begin_menu(shadow.data(), width, height, pitch_pixels * 2, height),
                    "Ripple menu begin failed");
            zrndr::draw_observer()->span(shadow.data() + 20 * pitch_pixels + 20, 2, 0xffff);
            hud.image(&button, 30, 30, 0, nullptr);
            run(shadow);
            const auto actual_scratch = zrndr::ripple_state().scratch;
            zrndr::draw_observer()->span(shadow.data() + 70 * pitch_pixels + 20, 2, 0xf800);
            hud.image(&button, 30, 70, 0, nullptr);
            zrndr::ripple(x, y, 5, 5, 3, 4.f, .5f, rect, zrndr::X87::k24);
            require(shadow == baseline && actual_scratch == expected_scratch,
                    "Ripple observation changed CPU pixels or persistent scratch");
            require(hud.seal_menu(), "Ripple menu did not seal");
            const auto regions = hud.frame_stats().resolved_regions;
            if (gpu)
                require(regions == 0 && recorder.images.size() == 1 && hud.has_menu_ripples(),
                        "GPU ripple allocated resolved textures");
            else {
                require(regions > 0 && regions <= 2, "CPU ripple notifications were not coalesced");
                const int band_width = clipped ? 36 : 80;
                const int band_rows = clipped ? 36 : 80;
                require(std::any_of(recorder.image_records.begin(), recorder.image_records.end(),
                                    [&](const auto &image) {
                                        return image.width == band_width &&
                                               image.height == band_rows;
                                    }),
                        "CPU ripple band lost copied columns or rows");
            }
            platform::MenuBackgroundLayerRect destination{13, 17, 240, 300};
            require(hud.submit_menu(&destination, false), "Ripple replay failed");
            require(!hud.has_menu_ripples(), "Submitted ripple commands were retained");
            if (gpu) {
                require(recorder.order == std::vector<char>{'d', 'd', 'r', 'd', 'd'} &&
                            recorder.ripples.size() == 1,
                        "Ripple lost draw order or recorded the no-op");
                const auto &pass = recorder.ripples.front();
                require(pass.center_x == 13 + (x + .5f) * 2 &&
                            pass.center_y == 17 + (y + .5f) * 3 && pass.scale_x == 2 &&
                            pass.scale_y == 3 && pass.inner == 5 && pass.outer == 40 &&
                            pass.amplitude == 3 && pass.wavelength == 4 && pass.phase == .5f &&
                            pass.has_clip,
                        "Ripple destination transform or wave parameters changed");
                if (clipped)
                    require(pass.clip_left == 13 && pass.clip_top == 20 && pass.clip_right == 233 &&
                                pass.clip_bottom == 302,
                            "Ripple clip transform changed");
                else
                    require(pass.clip_left == 13 && pass.clip_top == 17 && pass.clip_right == 253 &&
                                pass.clip_bottom == 317,
                            "Unclipped ripple lost destination sampling bounds");
            }
        }
    }
    Recorder recorder;
    recorder.gpu_ripple = true;
    sdlfe::GpuHud hud(recorder, options);
    auto shadow = initial;
    auto begin = [&] {
        zrndr::target2d() = {reinterpret_cast<uint8_t *>(shadow.data()), uint32_t(width),
                             uint32_t(height), uint32_t(pitch_pixels * 2), 6};
        require(hud.begin_menu(shadow.data(), width, height, pitch_pixels * 2, height),
                "Ripple fallback begin failed");
    };
    // Exercise surface intersections directly; invalid clips must not reach legacy CPU math.
    const int32_t oversized_clip[4]{-20, -10, width + 30, height + 25};
    begin();
    require(hud.ripple(shadow.data(), 20, 20, 1, 10, 3, 4.f, .5f, oversized_clip) &&
                hud.has_menu_ripples() && hud.seal_menu(),
            "Oversized ripple clip was not recorded");
    platform::MenuBackgroundLayerRect destination{13, 17, 240, 300};
    require(hud.submit_menu(&destination, false) && recorder.ripples.size() == 1,
            "Oversized ripple clip replay failed");
    const auto &oversized_pass = recorder.ripples.back();
    require(oversized_pass.has_clip && oversized_pass.clip_left == 13 &&
                oversized_pass.clip_top == 17 && oversized_pass.clip_right == 253 &&
                oversized_pass.clip_bottom == 317,
            "Oversized ripple clip escaped destination sampling bounds");
    for (const auto outside_clip : {std::array<int32_t, 4>{width, 0, width + 10, 20},
                                    std::array<int32_t, 4>{-20, -10, 0, 20}}) {
        begin();
        const auto command_count = recorder.order.size();
        const auto ripple_count = recorder.ripples.size();
        require(hud.ripple(shadow.data(), 20, 20, 1, 10, 3, 4.f, .5f, outside_clip.data()) &&
                    !hud.has_menu_ripples(),
                "Off-surface ripple clip produced a command");
        require(!hud.seal_menu() && !hud.submit_menu(&destination, false) &&
                    recorder.order.size() == command_count &&
                    recorder.ripples.size() == ripple_count,
                "Off-surface ripple submission emitted commands");
    }
    // Validate rejection at the observer boundary without feeding invalid FP into legacy CPU math.
    for (int failure = 0; failure < 5; ++failure) {
        begin();
        uint8_t alpha = 0;
        if (failure == 0)
            zrndr::target2d().format = 5;
        if (failure == 1)
            zrndr::layer_cover().alpha = &alpha;
        const float wavelength = failure == 2   ? 0.f
                                 : failure == 3 ? std::numeric_limits<float>::infinity()
                                                : 4.f;
        const float phase = failure == 4 ? std::numeric_limits<float>::quiet_NaN() : .5f;
        require(hud.ripple(shadow.data(), 20, 20, 1, 10, 3, wavelength, phase, nullptr),
                "Invalid GPU ripple did not handle fallback");
        zrndr::layer_cover() = {};
        require(!hud.seal_menu() && hud.frame_stats().fallback && !hud.has_menu_ripples(),
                "Invalid GPU ripple did not select native composition");
    }
    begin();
    require(!hud.ripple(initial.data(), 20, 20, 1, 10, 3, 4.f, .5f, nullptr),
            "Ripple claimed another target surface");
    const int32_t empty_clip[4]{4, 5, 4, 8};
    require(hud.ripple(shadow.data(), 20, 20, 1, 10, 3, 4.f, .5f, empty_clip) &&
                !hud.has_menu_ripples(),
            "Empty ripple clip produced a command");
    require(hud.ripple(shadow.data(), 20, 20, 1, 10, 3, 4.f, .5f, nullptr),
            "Ripple recording failed");
    require(hud.seal_menu(), "Preflight fixture did not seal");
    recorder.ripple_preflight_throws = true;
    require(!hud.submit_menu() && hud.frame_stats().fallback && !hud.has_menu_ripples(),
            "Ripple preflight failure retained GPU commands");
    zrndr::target2d() = {};
    zrndr::set_finish_target(nullptr, 0, 0, 0);
}
void artwork_checks(const std::filesystem::path& directory) {
  std::filesystem::create_directories(directory);
  const auto path = directory / "0000000000000001.rgba";
  std::array<uint8_t, 36> bytes{};
  std::memcpy(bytes.data(), "MW3H", 4);
  bytes[4] = 2;
  bytes[8] = 1;
  const float uv[] = {.25f, 0, .75f, 1};
  std::memcpy(bytes.data() + 12, uv, sizeof uv);
  const uint8_t pixels[] = {200, 100, 50, 128, 255, 200, 100, 0};
  std::memcpy(bytes.data() + 28, pixels, 8);
  auto write = [&](size_t count) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), count);
  };
  write(bytes.size());
  auto loaded = platform::load_hud_artwork(directory);
  require(loaded.size() == 1 && loaded.at(1)->pixels == std::vector<uint32_t>{0x80193264, 0},
          "MW3H premultiplication changed");
  require(loaded.at(1)->u0 == .25f && loaded.at(1)->u1 == .75f, "MW3H crop was lost");
  write(35);
  rejects([&] { platform::load_hud_artwork(directory); });
  bytes[4] = 0;
  write(36);
  rejects([&] { platform::load_hud_artwork(directory); });
  bytes[4] = 2;
  bytes[24] = 0;
  bytes[25] = 0;
  bytes[26] = 0x80;
  bytes[27] = 0x7f;
  write(36);
  rejects([&] { platform::load_hud_artwork(directory); });
  uint16_t opaque[] = {0xf800, 0};
  require(platform::hud_identity(2, 1, opaque, 2) == 0xdaa81911a07d967eULL,
          "Private HUD fingerprint contract changed");
  rejects([&] { platform::hud_identity(2, 2, opaque, 2); });

  const auto first_root = directory / "first";
  const auto second_root = directory / "second";
  std::filesystem::create_directories(first_root / "ui" / "sprites");
  std::filesystem::create_directories(second_root / "ui" / "sprites");
  const auto sprite = "ui/sprites/daa81911a07d967e.rgba";
  std::memcpy(bytes.data() + 12, uv, sizeof uv);
  write(bytes.size());
  std::filesystem::copy_file(path, first_root / sprite);
  bytes[28] = 9;
  write(bytes.size());
  std::filesystem::copy_file(path, second_root / sprite);
  Recorder recorder;
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;
  options.artwork = {first_root.string(), second_root.string()};
  StderrCapture diagnostics(directory / "conflict.log");
  {
    sdlfe::GpuHud hud(recorder, options);
    std::array<uint16_t, 2> shadow{};
    zimg::Texture source{};
    source.width = source.width_again = 2;
    source.height = 1;
    source.pixels = opaque;
    source.flags = zimg::kTwoBytes;
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), 2, 1, 4, 6};
    hud.begin(shadow.data(), 2, 1, 4, 3);
    zrndr::blit16(&source, 0, 0, 0, nullptr);
    require(hud.finish(), "Conflicting HUD artwork did not draw");
    require(recorder.images == std::vector<std::vector<uint32_t>>{{0x80193264, 0}},
            "Conflicting HUD artwork did not keep the first pack's pixels");
    require(recorder.draws.size() == 1 && recorder.draws[0].state.texture == 0,
            "Conflicting HUD artwork did not draw the uploaded winning texture");
    // An unchanged image keeps its replacement without being read again. A changed one is read.
    const auto draw_again = [&] {
      hud.begin(shadow.data(), 2, 1, 4, 3);
      zrndr::blit16(&source, 0, 0, 0, nullptr);
      recorder.draws.clear();
      require(hud.finish(), "Repeated HUD artwork did not draw");
      return recorder.images.at(size_t(recorder.draws.at(0).state.texture));
    };
    const std::vector<uint32_t> replacement{0x80193264, 0};
    require(draw_again() == replacement && hud.source_reads() == 1,
            "Unchanged HUD artwork was read again or lost its replacement");
    opaque[0] = 0x001f;
    require(draw_again() == std::vector<uint32_t>{0xffff0000, 0xff000000} &&
                hud.source_reads() == 2,
            "Changed HUD image kept its old replacement");
    opaque[0] = 0xf800;
    require(draw_again() == replacement && hud.source_reads() == 3,
            "Restored HUD image did not get its replacement back");
    zrndr::target2d() = {};
  }
  const auto expected = "GPU HUD: conflicting identity daa81911a07d967e; keeping " +
                        first_root.string() + ", skipping " + second_root.string();
  require(diagnostics.text().find(expected) != std::string::npos,
          "Conflicting HUD artwork did not report the identity and winning/skipped packs");
}
// The HUD skips reading an image that has not changed. Every input that can change the result is
// altered in turn here, and the long-lived HUD must draw what a new HUD draws.
void unchanged_image_checks() {
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;
  std::array<uint16_t, 48> canvas{};
  const auto previous_target = zrndr::target2d();
  zrndr::target2d() = {reinterpret_cast<uint8_t*>(canvas.data()), 8, 6, 16, 6};
  // Three pixels a row with two used: the third is padding and must not matter.
  std::array<uint16_t, 6> colours{0xf800, 0x07e0, 0x1111, 0x001f, 0xffff, 0x2222};
  std::array<uint8_t, 6> indices{0, 1, 0, 2, 3, 0};
  std::array<uint8_t, 6> alpha{255, 128, 0, 64, 255, 0};
  std::array<uint16_t, 4> palette{0xf800, 0x07e0, 0x001f, 0xffff};
  zimg::Texture source{};
  source.width = source.height = 2;
  source.width_again = 3;
  source.pixels = colours.data();
  source.flags = zimg::kTwoBytes;
  uint16_t key = 0;

  Recorder kept_recorder;
  sdlfe::GpuHud kept_hud(kept_recorder, options);
  const auto drawn_pixels = [&](sdlfe::GpuHud& hud, Recorder& recorder) {
    hud.begin(canvas.data(), 8, 6, 16, 18);
    // Called directly, because blit16 sends mission images with an alpha plane another way.
    hud.image(&source, 1, 1, key, nullptr);
    recorder.draws.clear();
    require(hud.finish(), "Unchanged-image fixture did not draw");
    return recorder.images.at(size_t(recorder.draws.at(0).state.texture));
  };
  const auto check = [&](const char* change, bool must_read) {
    const uint64_t reads_before = kept_hud.source_reads();
    const auto kept = drawn_pixels(kept_hud, kept_recorder);
    Recorder new_recorder;
    sdlfe::GpuHud new_hud(new_recorder, options);
    const std::string step = change;
    require(kept == drawn_pixels(new_hud, new_recorder),
            (step + ": HUD image is out of date").c_str());
    const bool was_read = kept_hud.source_reads() != reads_before;
    require(was_read == must_read,
            (step + (must_read ? ": changed image was not read" : ": unchanged image was read"))
                .c_str());
  };
  check("first draw", true);
  check("same image", false);
  colours[2] = 0x3333;
  check("row padding", false);
  colours[4] = 0x8410;
  check("last pixel", true);
  source.flags |= zimg::kAlpha;
  check("transparency flag", true);
  key = 0x07e0;
  check("transparent colour", true);
  source.alpha = alpha.data();
  check("alpha added", true);
  check("same image with alpha", false);
  alpha[4] = 100;
  check("alpha value", true);
  source.alpha = nullptr;
  check("alpha removed", true);
  source.pixels = indices.data();
  source.palette = palette.data();
  source.palette_count = 4;
  source.flags = 0;
  check("palette image", true);
  check("same palette image", false);
  palette[3] = 0x1234;
  check("palette colour", true);
  indices[1] = 2;
  check("palette index", true);
  // A file can claim more colours than a one-byte index reaches. Those must not even be read:
  // the game allocates 256.
  std::array<uint16_t, 300> long_palette{};
  std::copy(palette.begin(), palette.end(), long_palette.begin());
  source.palette = long_palette.data();
  source.palette_count = 300;
  check("long palette", true);
  long_palette[299] = 0x4321;
  check("colour no index reaches", false);
  source.width = 1;
  check("width", true);
  source.height = 1;
  check("height", true);

  // A menu may draw the layer's own erase colour; a mission frame must still fall back on it,
  // although the image is the one the menu just drew.
  uint16_t erase_colour[] = {0xf81f, 0x07e0, 0x001f, 0xffff};
  zimg::Texture erasing{};
  erasing.width = erasing.height = erasing.width_again = 2;
  erasing.pixels = erase_colour;
  erasing.flags = zimg::kTwoBytes;
  require(kept_hud.begin_menu(canvas.data(), 8, 6, 16, 18), "Menu frame did not start");
  kept_hud.image(&erasing, 1, 1, 0, nullptr);
  require(kept_hud.seal_menu(), "Menu did not accept the erase colour");
  kept_hud.begin(canvas.data(), 8, 6, 16, 18);
  kept_hud.image(&erasing, 1, 1, 0, nullptr);
  require(!kept_hud.finish() &&
              kept_hud.frame_stats().shadow_reasons.count("unkeyed layer erase") == 1,
          "Mission frame reused a menu image that it has to refuse");
  zrndr::target2d() = previous_target;
}
void drawing_checks() {
  Recorder recorder;
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;
  std::array<uint16_t, 48> baseline{}, shadow{};
  baseline.fill(0xf81f);
  shadow = baseline;
  uint16_t source_pixels[] = {0xf800, 0x07e0, 0x001f, 0};
  zimg::Texture source{};
  source.width = source.height = 2;
  source.width_again = 2;
  source.pixels = source_pixels;
  source.flags = zimg::kAlpha | zimg::kTwoBytes;
  auto target = [&](auto& pixels) {
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(pixels.data()), 8, 6, 16, 6};
  };
  auto paint = [&] {
    zrndr::blit16(&source, -1, 2, 0, nullptr);
    zrndr::line16(1, 1, 4, 1, 0xffff);
    zrndr::span_state().dest = zrndr::target2d().base + 4 * 16;
    zrndr::span_fill16(0x001f, 3);
  };
  target(baseline);
  paint();
  target(shadow);
  {
    sdlfe::GpuHud hud(recorder, options);
    const int previous = std::fegetround();
    std::fesetround(FE_DOWNWARD);
    std::feraiseexcept(FE_INVALID);
    const int flags = std::fetestexcept(FE_ALL_EXCEPT);
    hud.begin(shadow.data(), 8, 6, 16, 18);
    paint();
    require(hud.finish(), "Ordinary native HUD did not use GPU composition");
    require(std::fegetround() == FE_DOWNWARD && std::fetestexcept(FE_ALL_EXCEPT) == flags,
            "GPU HUD polluted native FP state");
    std::feclearexcept(FE_ALL_EXCEPT);
    std::fesetround(previous);
    require(shadow == baseline, "Observing draws changed the native CPU shadow");
    require(recorder.draws.size() == 4 && recorder.draws[0].state.sharp &&
                recorder.draws[1].primitive == platform::Primitive::kStrip &&
                recorder.draws[1].vertices.size() == 4 && hud.frame_stats().lines == 1 &&
                hud.frame_stats().points == 0,
            "GPU HUD lost draw ordering or logical pixel coverage");
    const auto& vertices = recorder.draws[0].vertices;
    require(vertices[0].sx == 0 && vertices[0].sy == 2 && vertices[0].tu == .5f &&
                vertices[2].sx == 1 && vertices[2].sy == 4,
            "GPU image clip/crop changed");
    require(recorder.x == 3 && recorder.y == 4 && recorder.w == 5 && recorder.h == 6,
            "HUD did not restore world viewport");
    source_pixels[0] = 0;
    require(recorder.images[0][0] == 0xff0000ff, "GPU texture borrowed native pixels");
    hud.begin(shadow.data(), 8, 6, 16, 18);
    zrndr::observe_framebuffer_write(shadow.data(), "fixture read/write effect");
    require(!hud.finish(), "Read/write effect discarded the CPU compatibility layer");
    require(hud.frame_stats().shadow_reasons.at("fixture read/write effect") == 1,
            "Read/write effect did not report its menu fallback reason");
    const auto draws_before_observation = recorder.draws.size();
    const auto shadow_before_observation = shadow;
    hud.begin_observation(shadow.data(), 8, 6, 16, 18);
    zrndr::blit16(&source, 1, 2, 0, nullptr);
    require(hud.finish(), "Recorded menu image did not pass observation");
    // The previous frame fell back (shadow reason). begin resets the whole counter struct and finish
    // assigns the flag on every path, so this frame must not inherit that fallback.
    require(hud.frame_stats().images == 1 && hud.frame_stats().text_hits == 0 &&
                !hud.frame_stats().fallback && hud.frame_stats().shadow_reasons.empty(),
            "Recorded menu image counters were incorrect or inherited an earlier fallback");
    require(recorder.draws.size() == draws_before_observation && shadow != shadow_before_observation,
            "Menu observation submitted GPU draws or changed CPU blit behavior");
    require(!zrndr::draw_observer(), "Menu observation left a stale draw observer");
    hud.begin_observation(shadow.data(), 8, 6, 16, 18);
    zrndr::observe_framebuffer_write(shadow.data(), "fixture menu ripple");
    require(!hud.finish(), "Unsupported menu write did not request native fallback");
    require(hud.frame_stats().fallback &&
                hud.frame_stats().shadow_reasons.at("fixture menu ripple") == 1 &&
                !zrndr::draw_observer(),
            "Unsupported menu write lost its fallback reason or left a stale observer");
    hud.begin(shadow.data(), 8, 6, 16, 18);
    zrndr::line16(1, 1, 4, 1, 0xffff);
    zrndr::set_finish_target(shadow.data(), 8, 6, 16);
    zrndr::blur(nullptr, 3);
    require(!hud.finish(), "Pause combined blur discarded the CPU compatibility layer");
    baseline = shadow;
    zrndr::noise_table().assign(0x6401, 32);
    recorder.updates_allowed = true;
    target(baseline);
    zrndr::line16(1, 1, 4, 1, 0xffff);
    zrndr::set_finish_target(baseline.data(), 8, 6, 16);
    random_calls = 0;
    zrndr::static_fill(nullptr, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
    const int baseline_calls = random_calls;
    target(shadow);
    hud.begin(shadow.data(), 8, 6, 16, 18);
    zrndr::line16(1, 1, 4, 1, 0xffff);
    zrndr::set_finish_target(shadow.data(), 8, 6, 16);
    random_calls = 0;
    zrndr::static_fill(nullptr, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
    // #957: supported static is drawn as an overlay, so the frame keeps its GPU list (the line
    // above stays HD) instead of falling back; native pixels and random calls are unchanged.
    require(hud.frame_stats().static_overlays == 1 && hud.finish() &&
                !hud.frame_stats().fallback && shadow == baseline &&
                random_calls == baseline_calls,
            "Damage static changed native pixels/random calls or was not drawn as an overlay");
    {
      // A sparse mask: pixels the static did not paint are transparent in the overlay, and
      // painted ones carry the target's own colour.
      auto& table = zrndr::noise_table();
      for (size_t i = 0; i < table.size(); ++i) table[i] = (i % 2) ? 0 : 255;
      target(shadow);
      const auto before_static = shadow;
      const unsigned updates_before = recorder.updates;
      hud.begin(shadow.data(), 8, 6, 16, 18);
      zrndr::set_finish_target(shadow.data(), 8, 6, 16);
      zrndr::static_fill(nullptr, 0.5, 0x001f, 0x07e0, 0xf800, fixed_random);
      require(hud.finish() && !hud.frame_stats().fallback && recorder.updates == updates_before + 1,
              "Sparse damage static was not uploaded as one overlay image");
      const auto &overlay = recorder.last_upload;
      size_t transparent = 0, opaque = 0;
      bool colours_match = true;
      // static_fill(nullptr) covers [0, width-1) x [0, height-1): a 7 x 5 overlay.
      for (int row = 0; row < 5; ++row)
        for (int col = 0; col < 7; ++col) {
          const uint32_t pixel = overlay[size_t(row) * 7 + col];
          const uint16_t now = shadow[size_t(row) * 8 + col];
          if (pixel == 0) {
            ++transparent;
            colours_match = colours_match && now == before_static[size_t(row) * 8 + col];
          } else {
            ++opaque;
            colours_match = colours_match && pixel == platform::rgb565::to_rgba8(now);
          }
        }
      require(transparent > 0 && opaque > 0 && colours_match,
              "Static overlay mask or colours did not match what static_fill painted");
      table.assign(0x6401, 32);
    }
    {
      // Missions draw the HUD with a coverage plane, and the overlay applies its rule per painted
      // pixel. Table byte 32 < 0x55, so every painted pixel is lo (0x001f).
      // - column 0 still holds the colour a blend recorded there: the GPU list already shows that
      //   blend, so the overlay leaves it transparent rather than blending it twice;
      // - column 1 has a recorded alpha but another colour: the new colour is opaque;
      // - columns without a recorded alpha are opaque.
      std::vector<uint8_t> alpha(8 * 6, 0);
      std::vector<uint16_t> colours(8 * 6, 0);
      for (int row = 0; row < 6; ++row) {
        alpha[size_t(row) * 8] = alpha[size_t(row) * 8 + 1] = 128;
        colours[size_t(row) * 8] = 0x001f;
        colours[size_t(row) * 8 + 1] = 0x07e0;
      }
      const auto saved_cover = zrndr::layer_cover();
      const unsigned updates_before = recorder.updates;
      target(shadow);
      hud.begin(shadow.data(), 8, 6, 16, 18);
      zrndr::layer_cover() = {alpha.data(), colours.data(), 0xf81f};
      zrndr::set_finish_target(shadow.data(), 8, 6, 16);
      zrndr::static_fill(nullptr, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
      zrndr::layer_cover() = saved_cover;
      const uint32_t lo_opaque = platform::rgb565::to_rgba8(0x001f);
      require(hud.finish() && !hud.frame_stats().fallback &&
                  recorder.updates == updates_before + 1 && recorder.last_upload[0] == 0 &&
                  recorder.last_upload[1] == lo_opaque && recorder.last_upload[2] == lo_opaque,
              "Static overlay did not apply the coverage plane's rule");
    }
    {
      // A painted pixel that is the layer key would be erased to the world by the canvas, which
      // an overlay drawn on top cannot do: the static declines and falls back, with or without a
      // coverage plane.
      std::vector<uint8_t> alpha(8 * 6, 0);
      std::vector<uint16_t> colours(8 * 6, 0);
      const auto saved_cover = zrndr::layer_cover();
      for (const bool with_plane : {false, true}) {
        target(shadow);
        hud.begin(shadow.data(), 8, 6, 16, 18);
        if (with_plane) zrndr::layer_cover() = {alpha.data(), colours.data(), 0xf81f};
        zrndr::set_finish_target(shadow.data(), 8, 6, 16);
        zrndr::static_fill(nullptr, 1, 0xf81f, 0xf81f, 0xf81f, fixed_random);
        zrndr::layer_cover() = saved_cover;
        require(!hud.finish() && hud.frame_stats().static_overlays == 0 &&
                    hud.frame_stats().shadow_reasons.count("damage static") == 1,
                "Static painting the layer key did not fall back");
      }
    }
    {
      // A panel rectangle away from the origin on a padded target (pitch 24 bytes for 8 pixels):
      // the overlay is the rectangle's size, carries the pixels at that offset and is drawn there,
      // nearest-sampled, after the frame's earlier draws.
      std::vector<uint16_t> padded(12 * 6, 0x1234);
      const int32_t panel[4] = {2, 1, 6, 4};
      const size_t images_before = recorder.images.size();
      const auto saved_target = zrndr::target2d();
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(padded.data()), 8, 6, 24, 6};
      hud.begin(padded.data(), 8, 6, 24, 18);
      zrndr::set_finish_target(padded.data(), 8, 6, 24);
      zrndr::line16(0, 5, 7, 5, 0xffff);
      zrndr::static_fill(panel, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
      recorder.draws.clear();
      const bool finished = hud.finish();
      zrndr::target2d() = saved_target;
      bool pixels_match = recorder.images.size() == images_before + 1 &&
                          recorder.image_records.back().width == 4 &&
                          recorder.image_records.back().height == 3;
      for (int row = 0; pixels_match && row < 3; ++row)
        for (int col = 0; col < 4; ++col)
          pixels_match = pixels_match &&
                         recorder.images.back()[size_t(row) * 4 + col] ==
                             platform::rgb565::to_rgba8(padded[size_t(row + 1) * 12 + col + 2]);
      const Recorder::Draw* overlay_draw = nullptr;
      size_t overlay_index = 0;
      for (size_t i = 0; i < recorder.draws.size(); ++i)
        if (recorder.draws[i].state.texture >= 0 &&
            recorder.draws[i].state.filter == platform::TextureFilter::kNearest)
          overlay_draw = &recorder.draws[i], overlay_index = i;
      float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
      if (overlay_draw)
        for (const auto& vertex : overlay_draw->vertices) {
          min_x = std::min(min_x, vertex.sx), max_x = std::max(max_x, vertex.sx);
          min_y = std::min(min_y, vertex.sy), max_y = std::max(max_y, vertex.sy);
        }
      // The recorder sees native 640x480-style coordinates: the panel rectangle itself.
      const bool placed = overlay_draw && overlay_index > 0 && std::abs(min_x - 2) < .01f &&
                          std::abs(min_y - 1) < .01f && std::abs(max_x - 6) < .01f &&
                          std::abs(max_y - 4) < .01f;
      if (!placed && overlay_draw)
        std::fprintf(stderr, "static overlay drawn at %g,%g - %g,%g (draw %zu)\n", min_x, min_y,
                     max_x, max_y, overlay_index);
      require(finished && !hud.frame_stats().fallback && pixels_match && placed,
              "Offset static overlay had the wrong size, pixels, placement or order");
    }
    {
      // A rectangle not wholly inside the target keeps the per-pixel notification, so the frame
      // falls back exactly as before and the native pixels match an unobserved run.
      // Start on row one so x = -1 lands in the preceding row within the backing array.
      const int32_t outside[4] = {-1, 1, 4, 4};
      auto unobserved = shadow;
      target(unobserved);
      zrndr::set_finish_target(unobserved.data(), 8, 6, 16);
      zrndr::static_fill(outside, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
      target(shadow);
      hud.begin(shadow.data(), 8, 6, 16, 18);
      zrndr::set_finish_target(shadow.data(), 8, 6, 16);
      zrndr::static_fill(outside, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
      require(!hud.finish() && hud.frame_stats().static_overlays == 0 &&
                  hud.frame_stats().shadow_reasons.count("damage static") == 1 &&
                  shadow == unobserved,
              "Static outside the target did not keep the per-pixel fallback");
    }
    {
      // A failed static overlay texture allocation falls back without counting the overlay as
      // drawn or resolved.
      Recorder failing;
      failing.allocation_fails = true;
      sdlfe::GpuHud failed_hud(failing, options);
      target(shadow);
      failed_hud.begin(shadow.data(), 8, 6, 16, 18);
      zrndr::set_finish_target(shadow.data(), 8, 6, 16);
      zrndr::static_fill(nullptr, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
      require(!failed_hud.finish(),
              "Static overlay frame did not fall back after texture allocation failure");
      require(failed_hud.frame_stats().fallback,
              "Static overlay allocation failure did not mark frame as fallback");
      require(failed_hud.frame_stats().shadow_reasons.count(
                  "static overlay texture allocation failed") == 1,
              "Static overlay allocation failure did not record the expected shadow reason");
      require(failed_hud.frame_stats().static_overlays == 0,
              "Failed static overlay still incremented frame static_overlays");
      require(failed_hud.frame_stats().resolved_regions == 0,
              "Failed static overlay still incremented frame resolved_regions");
      require(failing.draws.empty(), "Failed static overlay still emitted draws");
    }
    {
        // #1415: a panel's static refills the same texture every frame. A new or released texture
        // would change the HUD's reserved set and make the game wait for the render worker.
        auto static_frame = [&](const std::vector<const int32_t *> &panels) {
            target(shadow);
            hud.begin(shadow.data(), 8, 6, 16, 18);
            zrndr::set_finish_target(shadow.data(), 8, 6, 16);
            for (const int32_t *panel : panels)
                zrndr::static_fill(panel, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
            recorder.draws.clear();
            require(hud.finish(), "Static overlay frame fell back");
            std::vector<int32_t> textures;
            for (const auto &draw : recorder.draws)
                if (draw.state.texture >= 0)
                    textures.push_back(draw.state.texture);
            return textures;
        };
        // Two panels of one size in a frame need a texture each, since draws are submitted last.
        const int32_t left_panel[4] = {0, 0, 3, 2}, right_panel[4] = {4, 3, 7, 5};
        const auto first_frame = static_frame({left_panel, right_panel});
        require(first_frame.size() == 2 && first_frame[0] != first_frame[1],
                "Two static panels of one size shared a texture in the same frame");
        const size_t images_before = recorder.images.size();
        const size_t released_before = recorder.released.size();
        const unsigned updates_before = recorder.updates;
        for (int frame = 0; frame < 5; ++frame)
            require(static_frame({left_panel, right_panel}) == first_frame,
                    "Panel static changed textures between frames");
        require(recorder.images.size() == images_before &&
                    recorder.released.size() == released_before &&
                    recorder.updates == updates_before + 10,
                "Panel static created or released textures instead of refilling them");
        // Once no static has shown for a while, its textures are released.
        for (int frame = 0; frame < 601; ++frame) {
            hud.begin(shadow.data(), 8, 6, 16, 18);
            hud.cancel();
        }
        require(
            std::count(recorder.released.begin(), recorder.released.end(), first_frame[0]) == 1 &&
                std::count(recorder.released.begin(), recorder.released.end(), first_frame[1]) == 1,
            "Idle static textures were not released");
        recorder.updates_allowed = false;
    }
    {
      // An RGB555 target is one the overlay cannot reproduce: it declines and the frame falls
      // back exactly as before, with the old reason.
      target(shadow);
      hud.begin(shadow.data(), 8, 6, 16, 18);
      zrndr::target2d().format = 5;
      zrndr::set_finish_target(shadow.data(), 8, 6, 16);
      zrndr::static_fill(nullptr, 1, 0x001f, 0x07e0, 0xf800, fixed_random);
      zrndr::target2d().format = 6;
      require(!hud.finish() && hud.frame_stats().fallback &&
                  hud.frame_stats().shadow_reasons.count("damage static") == 1,
              "Declined static overlay did not fall back with its reason");
    }
    hud.begin(shadow.data(), 8, 6, 16, 18);
    source_pixels[0] = 0xf81f;
    source.flags = zimg::kTwoBytes;
    zrndr::blit16(&source, 0, 0, 0, nullptr);
    require(!hud.finish(), "Unkeyed layer erase became opaque magenta");
    hud.begin(shadow.data(), 8, 6, 16, 18);
    hud.cancel();
    require(!zrndr::draw_observer() && !hud.finish(), "Cancelled target left a dangling observer");
    hud.begin(shadow.data(), 8, 6, 16, 18);
    require(!hud.finish(), "Empty list suppressed an unobserved canvas");
  }
  require(recorder.released.size() == recorder.images.size(),
          "HUD GPU textures leaked at shutdown");
  Recorder failing;
  failing.allocation_fails = true;
  {
    sdlfe::GpuHud hud(failing, options);
    hud.begin(shadow.data(), 8, 6, 16, 18);
    source_pixels[0] = 0xf800;
    source.flags = zimg::kAlpha | zimg::kTwoBytes;
    rejects([&] { zrndr::blit16(&source, 0, 0, 0, nullptr); });
    hud.cancel();
    require(failing.draws.empty(), "Texture allocation failure drew an untextured HUD");
  }
  zrndr::target2d() = {};
}

void menu_background_checks(const std::filesystem::path& directory) {
  class MenuRecorder : public Recorder {
   public:
    unsigned updates = 0;
    unsigned creation_attempts = 0;
    unsigned preflight_attempts = 0;
    bool fail_next_texture = false;
    bool throw_next_texture = false;
    bool throw_next_preflight = false;
    int dimension_limit = 16384;
    const sdlfe::FrameShape* shape = nullptr;
    void set_shape(const sdlfe::FrameShape* value) override { shape = value; }
    int32_t create_texture(int width, int height, const uint8_t* pixels, uint8_t type) override {
      ++creation_attempts;
      if (width > dimension_limit || height > dimension_limit)
          throw std::runtime_error("Synthetic device texture size limit");
      if (throw_next_texture) {
          throw_next_texture = false;
          throw std::runtime_error("Synthetic texture allocation failure");
      }
      if (fail_next_texture) {
        fail_next_texture = false;
        return -1;
      }
      return Recorder::create_texture(width, height, pixels, type);
    }
    void prepare_canvas_textures(const std::vector<int32_t> &textures) override {
        ++preflight_attempts;
        // GPU: the HD image and the maps whose passes are needed (2 to 6); CPU: the composition.
        require((textures.size() >= 3 && textures.size() <= 7) || textures.size() == 1,
                "Menu did not preflight its image and maps (GPU) or its composed texture (CPU)");
        if (throw_next_preflight) {
            throw_next_preflight = false;
            throw std::runtime_error("Synthetic deferred Vulkan texture allocation failure");
        }
    }
    void update_texture(int32_t handle, int width, int height, const uint8_t* pixels) override {
      auto& image = images.at(size_t(handle));
      require(image.size() == size_t(width) * height, "Menu updated a texture at the wrong size");
      std::memcpy(image.data(), pixels, image.size() * 4);
      ++updates;
    }
  };
  const auto path = directory / "menu-background.rgb";
  {
    std::ofstream file(path, std::ios::binary);
    const uint8_t header[24] = {'M', 'W', 'H', 'D', 'B', 'G', '1', 0,
                                16, 0, 0, 0, 16, 0, 0, 0, 8, 0, 0, 0, 8, 0, 0, 0};
    const std::array<uint8_t, 16 * 16 * 3> image{};
    file.write(reinterpret_cast<const char*>(header), sizeof header);
    file.write(reinterpret_cast<const char*>(image.data()), image.size());
    require(bool(file), "Cannot write synthetic menu image");
  }
  std::array<uint16_t, 64> original{}, frame{};
  original.fill(uint16_t((12 << 11) | (25 << 5) | 12));
  zimg::Texture source{};
  source.width = source.height = source.width_again = 8;
  source.pixels = original.data();
  zrndr::set_menu_background_source(&source);
  zrndr::begin_menu_background_frame();
  zrndr::target2d() = {reinterpret_cast<uint8_t*>(frame.data()), 8, 8, 16, 6};
  zrndr::blit16(&source, 0, 0, 0, nullptr);
  // The GPU path covers every gain and added light; only pieces that are not one wrapped
  // rectangle (here the right half repeats the left half's source) still need the CPU.
  const auto record_whole_background = [&] {
    zrndr::end_menu_background_frame();
    zrndr::blit16(&source, 0, 0, 0, nullptr);
  };
  const auto record_nonuniform_pieces = [&] {
    const zrndr::BlitRect left_half{0, 0, 4, 8};
    zrndr::end_menu_background_frame();
    zrndr::blit16(&source, 0, 0, 0, &left_half);
    zrndr::blit16(&source, 4, 0, 0, &left_half);
  };
  frame.fill(uint16_t((8 << 11) | (16 << 5) | 8));
  sdlfe::HudOptions options;
  options.menu_background = path.string();
  sdlfe::FrameShape shape;
  shape.fit = true;
  shape.frame_w = shape.frame_h = 8;
  MenuRecorder recorder;
  const auto present_preserving_float_state = [&](sdlfe::SdlScreen2D &screen) {
      std::fenv_t saved;
      std::fegetenv(&saved);
      std::fesetround(FE_DOWNWARD);
      std::feclearexcept(FE_ALL_EXCEPT);
      std::feraiseexcept(FE_INVALID | FE_DIVBYZERO);
      const int flags = std::fetestexcept(FE_ALL_EXCEPT);
      screen.present_16(frame.data(), 8, 8, 16, true);
      require(std::fegetround() == FE_DOWNWARD && std::fetestexcept(FE_ALL_EXCEPT) == flags,
              "Menu presentation changed guest rounding or exception flags");
      std::fesetenv(&saved);
  };
  {
    sdlfe::SdlScreen2D screen(&recorder, options, nullptr, &shape);
    require(recorder.images.size() == 1 && recorder.images[0].size() == 256,
            "HD menu image was not uploaded once during screen construction");
    present_preserving_float_state(screen);
    // A uniformly dimmed menu needs only the attenuation and overlay maps.
    require(recorder.images.size() == 3 && recorder.updates == 0 && recorder.draws.size() == 3,
            "GPU menu did not upload two frame-sized maps and draw three passes");
    require(recorder.shape == &shape && recorder.x == 3 && recorder.y == 4 &&
                recorder.w == 5 && recorder.h == 6,
            "Menu presentation did not restore the world shape and viewport");
    for (size_t index = 1; index < recorder.images.size(); ++index)
      require(recorder.images[index].size() == 64, "GPU menu allocated an output-sized map");
    require(recorder.draws[0].state.filter == platform::TextureFilter::kLinear &&
                recorder.draws[0].state.address_u == 1 &&
                recorder.draws[1].state.filter == platform::TextureFilter::kNearest &&
                recorder.draws[1].state.multiply && !recorder.draws[2].state.additive &&
                recorder.draws[2].state.blend,
            "GPU menu lost repeat sampling, exact map sampling or blend order");
    screen.present_16(frame.data(), 8, 8, 16, true);
    require(recorder.images.size() == 3 && recorder.updates == 0,
            "Unchanged GPU menu uploaded textures on a cache hit");
    const auto draws_before_invalid_stride = recorder.draws.size();
    screen.present_16(frame.data(), 8, 8, 15, true);
    require(recorder.draws.size() == draws_before_invalid_stride,
            "Menu read an invalid native stride instead of rejecting it without throwing");
    frame[0] = 0xf81f;
    present_preserving_float_state(screen);
    require(recorder.images.size() == 3 && recorder.updates == 2,
            "Changed GPU menu failed to update its maps or uploaded the immutable HD image");
    // Brightening (gain above 1) stays on the GPU: a boost map replaces the attenuation pass.
    auto before = recorder.draws.size();
    frame.fill(uint16_t((14 << 11) | (29 << 5) | 14));
    screen.present_16(frame.data(), 8, 8, 16, true);
    require(recorder.draws.size() == before + 3 && recorder.images.size() == 4 &&
                recorder.draws[before + 1].state.brighten && recorder.draws[before + 1].state.blend,
            "A brightened menu left the GPU path or lost its boost pass");
    // Lowered red under added light stays on the GPU too, through the subtract pass.
    before = recorder.draws.size();
    frame.fill(uint16_t((12 << 11) | (25 << 5) | 12));
    frame[9] = uint16_t((11 << 11) | (45 << 5) | 12);
    screen.present_16(frame.data(), 8, 8, 16, true);
    require(recorder.draws.size() == before + 4 && recorder.draws[before + 1].state.additive &&
                recorder.draws[before + 2].state.subtract,
            "Negative added light left the GPU path or lost its subtract pass");
    {
      // A resize (8x8 to 8x6 maps) recreates the needed maps at the new size and releases the
      // unneeded ones, whose old-size textures must not be reused when a later frame needs them.
      const auto images_before_resize = recorder.images.size();
      const auto released_before_resize = recorder.released.size();
      frame.fill(uint16_t((8 << 11) | (16 << 5) | 8));
      screen.present_16(frame.data(), 8, 6, 16, true);
      // Attenuate and overlay are made again at 8x6; boost, add and subtract (8x8) are dropped.
      require(recorder.images.size() == images_before_resize + 2 &&
                  recorder.released.size() == released_before_resize + 5 &&
                  recorder.images.back().size() == 48,
              "A menu resize kept old-size map textures or did not remake the needed ones");
      frame.fill(uint16_t((12 << 11) | (25 << 5) | 12));
      frame[9] = uint16_t((11 << 11) | (45 << 5) | 12);
      const auto draws_before = recorder.draws.size();
      screen.present_16(frame.data(), 8, 6, 16, true);
      require(recorder.images.size() == images_before_resize + 4 &&
                  recorder.images[recorder.images.size() - 1].size() == 48 &&
                  recorder.images[recorder.images.size() - 2].size() == 48 &&
                  recorder.draws.size() == draws_before + 4 &&
                  recorder.draws[draws_before + 2].state.subtract,
              "Maps needed again after a resize were not remade and uploaded at the new size");
      screen.present_16(frame.data(), 8, 8, 16, true);  // back to 8x8 for the checks below
    }
    before = recorder.draws.size();
    const auto images_before_fallback = recorder.images.size();
    record_nonuniform_pieces();
    frame.fill(uint16_t((8 << 11) | (16 << 5) | 8));
    screen.present_16(frame.data(), 8, 8, 16, true);
    require(recorder.draws.size() == before + 1 &&
                recorder.images.size() == images_before_fallback + 1,
            "A nonuniform source mapping did not select CPU composition");
    record_whole_background();
  }
  require(recorder.released.size() == recorder.images.size(), "Menu screen leaked GPU resources");
  MenuRecorder cpu;
  options.menu_background_renderer = "cpu";
  {
    sdlfe::SdlScreen2D screen(&cpu, options);
    require(cpu.images.empty(), "Explicit CPU mode uploaded an unused HD texture");
    screen.present_16(frame.data(), 8, 8, 16, true);
    require(cpu.images.size() == 1 && cpu.draws.size() == 1,
            "Explicit CPU mode did not retain the composed-texture path");
  }
  {
    // The Vulkan renderer allocates a stored texture only at flush; the CPU compositor now forces
    // that allocation inside its fallback scope. A deferred failure there must select the native
    // frame, not escape present_16, and must not leave a half-made texture behind.
    MenuRecorder deferred;
    {
      sdlfe::SdlScreen2D screen(&deferred, options);
      deferred.throw_next_preflight = true;
      present_preserving_float_state(screen);
      require(deferred.preflight_attempts == 1,
              "CPU compositor did not preflight its composed texture");
      require(deferred.draws.size() == 1,
              "A deferred CPU-compositor allocation failure did not present the native frame");
    }
    require(deferred.released.size() == deferred.images.size(),
            "A deferred CPU-compositor failure leaked its texture");
  }
  options.menu_background_renderer = "gpu";
  frame.fill(uint16_t((8 << 11) | (16 << 5) | 8));
  for (bool fail_hd_image : {true, false}) {
    MenuRecorder unavailable;
    unavailable.fail_next_texture = fail_hd_image;
    {
      sdlfe::SdlScreen2D screen(&unavailable, options);
      unavailable.fail_next_texture = !fail_hd_image;
      screen.present_16(frame.data(), 8, 8, 16, true);
      require(unavailable.draws.size() == 1,
              "Unavailable GPU menu resources did not select CPU composition");
      const auto attempts = unavailable.creation_attempts;
      screen.present_16(frame.data(), 8, 8, 16, true);
      require(unavailable.creation_attempts == attempts && unavailable.updates == 0,
              "Unavailable GPU menu retried allocation or reuploaded an unchanged CPU fallback");
    }
    require(unavailable.released.size() == unavailable.images.size(),
            "Unavailable GPU menu leaked partial texture resources");
  }
  for (int failure_kind : {0, 1, 2, 3}) {
      MenuRecorder throwing;
      throwing.throw_next_texture = failure_kind == 0;
      if (failure_kind == 3)
          throwing.dimension_limit = 12;
      {
          sdlfe::SdlScreen2D screen(&throwing, options);
          throwing.throw_next_texture = failure_kind == 1;
          throwing.throw_next_preflight = failure_kind == 2;
          present_preserving_float_state(screen);
          require(throwing.draws.size() == 1 && throwing.images.back().size() == 64,
                  "Throwing or over-limit menu allocation did not select the CPU compositor");
          const auto attempts = throwing.creation_attempts;
          const auto preflights = throwing.preflight_attempts;
          present_preserving_float_state(screen);
          require(throwing.creation_attempts == attempts &&
                      throwing.preflight_attempts == preflights,
                  "Menu retried a failed allocation instead of retaining the CPU fallback");
      }
      require(throwing.released.size() == throwing.images.size(),
              "Throwing GPU menu allocation leaked partial resources");
  }
  for (const char *mode : {"cpu", "gpu"}) {
      options.menu_background_renderer = mode;
      MenuRecorder invalid;
      {
          sdlfe::SdlScreen2D screen(&invalid, options);
          source.height = 7;
          present_preserving_float_state(screen);
          require(invalid.draws.size() == 1 &&
                      invalid.images.back()[0] == sdlfe::SdlScreen2D::rgba(frame[0], true),
                  "Mismatched menu inputs threw or failed to present the native frame");
          source.height = 8;
          source.alpha = reinterpret_cast<uint8_t *>(frame.data());
          present_preserving_float_state(screen);
          require(invalid.draws.size() == 2 &&
                      invalid.images.back()[0] == sdlfe::SdlScreen2D::rgba(frame[0], true),
                  "Invalid menu input layout failed to retain native presentation");
          source.alpha = nullptr;
      }
  }
  // A narrow fitted menu exposes a surround even without a real SDL window.
  // A nonuniform mapping forces fallback while the GPU image is still available.
  shape.frame_w = 4;
  record_nonuniform_pieces();
  frame.fill(uint16_t((14 << 11) | (29 << 5) | 14));
  std::vector<uint32_t> cpu_pixels;
  std::vector<platform::TLVertex> cpu_vertices;
  for (const char *mode : {"cpu", "gpu"}) {
      options.menu_background_renderer = mode;
      MenuRecorder fallback;
      sdlfe::SdlScreen2D screen(&fallback, options, nullptr, &shape);
      present_preserving_float_state(screen);
      require(fallback.draws.size() == 1,
              "GPU fallback painted a first-blit surround absent from requested CPU mode");
      if (cpu_pixels.empty()) {
          cpu_pixels = fallback.images.back();
          cpu_vertices = fallback.draws.front().vertices;
      } else {
          require(cpu_pixels == fallback.images.back(),
                  "GPU fallback changed CPU composition pixels");
          const auto &vertices = fallback.draws.front().vertices;
          for (size_t index = 0; index < vertices.size(); ++index)
              require(vertices[index].sx == cpu_vertices[index].sx &&
                          vertices[index].sy == cpu_vertices[index].sy,
                      "GPU fallback fitted its frame differently from requested CPU mode");
      }
  }
  zrndr::set_menu_background_source(nullptr);
  zrndr::target2d() = {};
}

void observation_checks() {
  Recorder recorder;
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;
  std::array<uint16_t, 48> shadow{}, baseline{};
  shadow.fill(0x1234);
  baseline = shadow;
  uint16_t pixels[] = {0xf800, 0x07e0, 0x001f, 0xffff};
  zimg::Texture image{};
  image.width = image.width_again = 2;
  image.height = 2;
  image.pixels = pixels;
  image.flags = zimg::kTwoBytes;
  auto set_target = [&](auto& target_pixels) {
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target_pixels.data()), 8, 6, 16, 6};
  };
  // The CPU result with no observer: observation must leave exactly these pixels.
  set_target(baseline);
  zrndr::blit16(&image, 1, 2, 0, nullptr);
  zrndr::blit16(&image, 4, 0, 0, nullptr);
  set_target(shadow);
  sdlfe::GpuHud hud(recorder, options);
  // Counting continues after the first fallback reason, and an observed frame allocates nothing.
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::observe_framebuffer_write(shadow.data(), "fixture reason one");
  zrndr::blit16(&image, 1, 2, 0, nullptr);
  zrndr::observe_framebuffer_write(shadow.data(), "fixture reason two");
  zrndr::blit16(&image, 4, 0, 0, nullptr);
  require(!hud.finish(), "Fallback frame reported support");
  require(hud.frame_stats().images == 2 && hud.frame_stats().fallback &&
              hud.frame_stats().shadow_reasons.at("fixture reason one") == 1 &&
              hud.frame_stats().shadow_reasons.at("fixture reason two") == 1,
          "Counts stopped at the first fallback");
  require(recorder.images.empty() && recorder.draws.empty(),
          "Observation allocated textures or submitted draws");
  require(shadow == baseline, "Observation changed the CPU pixels");
  // An empty observed frame is not a fallback.
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  require(!hud.finish() && !hud.frame_stats().fallback && hud.frame_stats().images == 0,
          "Empty frame counted as a fallback");
  // A target that already owns the draw observer is skipped instead of throwing.
  hud.begin(shadow.data(), 8, 6, 16, 18);
  require(!hud.begin_observation(shadow.data(), 8, 6, 16, 18),
          "Observation started while another target owned the draw observer");
  hud.cancel();
  require(!hud.begin_observation(nullptr, 8, 6, 16, 18) && !zrndr::draw_observer(),
          "Observation with an invalid target did not skip quietly");
  // Only the blit's crop is checked: an unkeyed magenta pixel outside it is no fallback.
  uint16_t erase_outside[] = {0xf81f, 0x07e0, 0x001f, 0xffff};
  zimg::Texture cropped = image;
  cropped.pixels = erase_outside;
  zrndr::BlitRect crop{1, 0, 2, 2};
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::blit16(&cropped, 1, 2, 0, &crop);
  require(hud.finish() && !hud.frame_stats().fallback, "Pixels outside the crop caused a fallback");
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::blit16(&cropped, 1, 2, 0, nullptr);
  require(!hud.finish() && hud.frame_stats().shadow_reasons.count("unkeyed layer erase") == 1,
          "Visible unkeyed magenta did not fall back");
  // Alpha 0 over magenta is transparent, not an erase.
  uint8_t clear_alpha[] = {0, 255, 255, 255};
  zimg::Texture alpha_image = cropped;
  alpha_image.alpha = clear_alpha;
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::blit16(&alpha_image, 1, 2, 0, nullptr);
  require(hud.finish() && !hud.frame_stats().fallback, "Transparent magenta caused a fallback");
  // Palette: an index past the palette inside the crop falls back; one outside it does not.
  uint8_t indices[] = {0, 9, 1, 1};
  uint16_t palette[] = {0xf800, 0x07e0};
  zimg::Texture indexed{};
  indexed.width = indexed.width_again = 2;
  indexed.height = 2;
  indexed.pixels = indices;
  indexed.palette = palette;
  indexed.palette_count = 2;
  zrndr::BlitRect first_column{0, 0, 1, 2};
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::blit16(&indexed, 1, 2, 0, &first_column);
  require(hud.finish() && !hud.frame_stats().fallback, "Bad palette index outside the crop fell back");
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::blit16(&indexed, 1, 2, 0, nullptr);
  require(!hud.finish() && hud.frame_stats().shadow_reasons.count("invalid image palette") == 1,
          "Bad palette index inside the crop did not fall back");
  // With an alpha plane the same bad index still falls back, but the CPU blit must still draw:
  // the native shadow is the fallback's output, so skipping it would drop the image entirely.
  uint8_t opaque_alpha[] = {255, 255, 255, 255};
  zimg::Texture indexed_alpha = indexed;
  indexed_alpha.alpha = opaque_alpha;
  shadow[2 * 8 + 1] = 0;
  shadow[3 * 8 + 2] = 0;
  require(hud.begin_observation(shadow.data(), 8, 6, 16, 18), "Observation did not start");
  zrndr::blit16(&indexed_alpha, 1, 2, 0, nullptr);
  require(!hud.finish() && hud.frame_stats().shadow_reasons.count("invalid image palette") == 1,
          "Bad palette index under an alpha plane did not fall back");
  require(shadow[2 * 8 + 1] == 0xf800 && shadow[3 * 8 + 2] == 0x07e0,
          "Bad palette index under an alpha plane skipped the CPU blit");
  zrndr::target2d() = {};
}

uint32_t expand_565(uint16_t colour) {
  return ((colour >> 11) * 255 / 31) | (((colour >> 5) & 63) * 255 / 63) << 8 |
         ((colour & 31) * 255 / 31) << 16 | 0xff000000u;
}

void replay_recorder_draws(const Recorder& recorder, int width, int height,
                           std::vector<uint32_t>& canvas) {
  require(int(canvas.size()) == width * height, "Replay canvas size mismatch");
  for (const auto& draw : recorder.draws) {
    if (draw.primitive == platform::Primitive::kFan) {
      require(draw.vertices.size() == 4, "Expected 4-vertex fan quad in replay");
      const int x0 = int(std::lround(draw.vertices[0].sx));
      const int y0 = int(std::lround(draw.vertices[0].sy));
      const int x1 = int(std::lround(draw.vertices[2].sx));
      const int y1 = int(std::lround(draw.vertices[2].sy));
      const float u0 = draw.vertices[0].tu;
      const float v0 = draw.vertices[0].tv;
      const float u1 = draw.vertices[2].tu;
      const float v1 = draw.vertices[2].tv;
      for (int y = std::max(0, y0); y < std::min(height, y1); ++y) {
        for (int x = std::max(0, x0); x < std::min(width, x1); ++x) {
          uint32_t src_rgba = 0;
          if (draw.state.texture >= 0) {
            const auto& img = recorder.image_records.at(size_t(draw.state.texture));
            float u = u0 + (float(x - x0) + 0.5f) / float(x1 - x0) * (u1 - u0);
            float v = v0 + (float(y - y0) + 0.5f) / float(y1 - y0) * (v1 - v0);
            if (draw.state.address_u == 1) u = u - std::floor(u);
            if (draw.state.address_v == 1) v = v - std::floor(v);
            const int tx = std::clamp(int(u * img.width), 0, img.width - 1);
            const int ty = std::clamp(int(v * img.height), 0, img.height - 1);
            src_rgba = img.pixels[size_t(ty) * img.width + tx];
          } else {
            const uint32_t argb = draw.vertices[0].diffuse;
            src_rgba = (argb & 0xff00ff00u) | ((argb >> 16) & 0xffu) | ((argb & 0xffu) << 16);
          }
          const unsigned alpha = src_rgba >> 24;
          if (alpha == 0) continue;
          if (alpha == 255) {
            canvas[size_t(y) * width + x] = src_rgba;
          } else {
            const uint32_t dst_rgba = canvas[size_t(y) * width + x];
            uint32_t out = 0xff000000u;
            for (int shift = 0; shift < 24; shift += 8) {
              const unsigned s_ch = (src_rgba >> shift) & 0xffu;
              const unsigned d_ch = (dst_rgba >> shift) & 0xffu;
              const unsigned blended =
                  std::min(255u, s_ch + (d_ch * (255u - alpha) + 127u) / 255u);
              out |= blended << shift;
            }
            canvas[size_t(y) * width + x] = out;
          }
        }
      }
    } else if (draw.primitive == platform::Primitive::kStrip) {
      require(draw.state.texture < 0, "Strip replay requires untextured pixel geometry");
      // Pixel batches join quads with degenerate triangles. Rasterize the strip itself so
      // connectors cannot be mistaken for pixels, including when one pixel covers 3x3 samples.
      for (size_t index = 2; index < draw.vertices.size(); ++index) {
        const auto& first = draw.vertices[index - 2];
        const auto& second = draw.vertices[index - 1];
        const auto& third = draw.vertices[index];
        const auto edge = [](const platform::TLVertex& start, const platform::TLVertex& end,
                             float x, float y) {
          return (end.sx - start.sx) * (y - start.sy) -
                 (end.sy - start.sy) * (x - start.sx);
        };
        const float area = edge(first, second, third.sx, third.sy);
        if (area == 0.f) continue;
        const int left =
            std::max(0, int(std::floor(std::min({first.sx, second.sx, third.sx}))));
        const int top =
            std::max(0, int(std::floor(std::min({first.sy, second.sy, third.sy}))));
        const int right =
            std::min(width, int(std::ceil(std::max({first.sx, second.sx, third.sx}))));
        const int bottom =
            std::min(height, int(std::ceil(std::max({first.sy, second.sy, third.sy}))));
        const uint32_t argb = first.diffuse;
        const uint32_t rgba =
            (argb & 0xff00ff00u) | ((argb >> 16) & 0xffu) | ((argb & 0xffu) << 16);
        require((rgba >> 24) == 255, "Strip replay requires opaque pixel geometry");
        for (int y = top; y < bottom; ++y) {
          for (int x = left; x < right; ++x) {
            const float first_edge = edge(first, second, x + .5f, y + .5f);
            const float second_edge = edge(second, third, x + .5f, y + .5f);
            const float third_edge = edge(third, first, x + .5f, y + .5f);
            const bool inside = area > 0.f
                                    ? first_edge >= 0.f && second_edge >= 0.f && third_edge >= 0.f
                                    : first_edge <= 0.f && second_edge <= 0.f && third_edge <= 0.f;
            if (inside) canvas[size_t(y) * width + x] = rgba;
          }
        }
      }
    }
  }
}

class CursorTestHost : public ztwod::Host {
 public:
  zimg::Texture* screen_grab_rect(int32_t, ztwod::Rect* r, zimg::Texture* into) override {
    const zrndr::Target2D& t = zrndr::target2d();
    if (!t.base || !r || !into || !into->pixels) return nullptr;
    ztwod::Rect c = *r;
    if (c.left < 0) c.left = 0;
    if (c.top < 0) c.top = 0;
    if (c.right > int32_t(t.width)) c.right = int32_t(t.width);
    if (c.bottom > int32_t(t.height)) c.bottom = int32_t(t.height);
    if (c.right <= c.left || c.bottom <= c.top) return nullptr;
    const int w = c.right - c.left, h = c.bottom - c.top;
    if (into->width < w || into->height < h) return nullptr;
    for (int y = 0; y < h; ++y) {
      std::memcpy(static_cast<uint16_t*>(into->pixels) + size_t(y) * into->width,
                  t.base + size_t(c.top + y) * t.pitch + size_t(c.left) * 2, size_t(w) * 2);
    }
    *r = c;
    return into;
  }
};

struct LegacyObserver final : zrndr::DrawObserver {
  unsigned fallbacks = 0;
  std::string last_reason;
  void image(const zimg::Texture*, int32_t, int32_t, uint16_t, const zrndr::BlitRect*) override {}
  void pixel(const uint16_t*, uint16_t) override {}
  void span(const uint16_t*, uint32_t, uint16_t) override {}
  void framebuffer_write(const void*, const char* operation) override {
    ++fallbacks;
    last_reason = operation ? operation : "";
  }
};

struct ScopedStageBGlobals {
  zrndr::Target2D saved_target = zrndr::target2d();
  zrndr::FinishTarget saved_finish_target = zrndr::finish_target();
  zrndr::TintState saved_tint = zrndr::tint_state();
  zrndr::FinishMachine saved_machine = zrndr::finish_machine();
  zrndr::LayerCover saved_cover = zrndr::layer_cover();
  ztwod::Host* saved_host = &ztwod::host();
  std::fenv_t saved_fenv{};
  ScopedStageBGlobals() { std::fegetenv(&saved_fenv); }
  ~ScopedStageBGlobals() {
    zrndr::set_draw_observer(nullptr);
    zrndr::target2d() = saved_target;
    zrndr::finish_target() = saved_finish_target;
    zrndr::tint_state() = saved_tint;
    zrndr::finish_machine() = saved_machine;
    zrndr::layer_cover() = saved_cover;
    ztwod::set_host(saved_host);
    zvid::set_pixel_format(5, 6, 5);
    std::fesetenv(&saved_fenv);
  }
};

void stage_b_primitive_checks(const std::filesystem::path& directory) {
  ScopedStageBGlobals globals_guard;
  require(zrndr::kCursorUsesMenuLogicalTransform,
          "Cursor logical menu transform policy constant changed");

  // 0. DrawObserver default resolved_region delegates to framebuffer_write for legacy observers.
  {
    LegacyObserver legacy;
    uint16_t dummy = 0;
    legacy.resolved_region(&dummy, 1, 1, 2, "legacy delegate check");
    require(legacy.fallbacks == 1 && legacy.last_reason == "legacy delegate check",
            "DrawObserver::resolved_region did not delegate to framebuffer_write by default");
  }

  // 0b. ScopedMuteDrawObserver: nested mutes restore the original observer, and an observer
  //     installed inside a muted scope survives the scope's exit instead of being replaced by
  //     the stale saved pointer.
  {
    LegacyObserver original, installed_inside;
    zrndr::set_draw_observer(&original);
    {
      zrndr::ScopedMuteDrawObserver outer;
      {
        zrndr::ScopedMuteDrawObserver inner;
        require(zrndr::draw_observer() == nullptr, "Nested mute did not clear the observer");
      }
      require(zrndr::draw_observer() == nullptr, "Inner mute exit unmuted the outer scope");
    }
    require(zrndr::draw_observer() == &original, "Nested mutes did not restore the observer");
    {
      zrndr::ScopedMuteDrawObserver mute;
      zrndr::set_draw_observer(&installed_inside);
    }
    require(zrndr::draw_observer() == &installed_inside,
            "Observer installed inside a muted scope was overwritten on scope exit");
    zrndr::set_draw_observer(nullptr);
  }

  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;

  // 1. Alpha edge values (0,3,4,7,8,251,252,255), green signed down-rounding, source/dest extremes,
  //    palette index vs color key, alpha-over-key precedence, and representative green alpha glow
  //    artwork on a padded-pitch canvas.
  {
    constexpr int width = 10, height = 7, pitch_px = 12, pitch_bytes = 24;
    std::vector<uint16_t> initial(size_t(pitch_px) * height);
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < pitch_px; ++x)
        initial[size_t(y) * pitch_px + x] =
            (x & 1) ? uint16_t(0xffffu) : uint16_t((15u << 11) | (40u << 5) | 20u);
    initial[3] = uint16_t(63u << 5);  // max green dest for signed down-rounding check

    uint16_t alpha_pixels[16] = {
        0xf800, 0x07e0, 0x001f, 0x0000, 0xffff, 0xf81f, 0x07ff, 0xffe0,
        0x1234, 0x5678, 0x9abc, 0xdef0, 0x0000, 0xffff, 0xf800, 0x07e0};
    uint8_t alpha_plane[16] = {0, 3, 4, 7, 8, 128, 251, 252, 255, 0, 4, 251, 252, 3, 8, 255};
    zimg::Texture alpha_img{};
    alpha_img.width = 8;
    alpha_img.height = 2;
    alpha_img.width_again = 8;
    alpha_img.pixels = alpha_pixels;
    alpha_img.alpha = alpha_plane;
    alpha_img.flags = zimg::kAlpha | zimg::kTwoBytes;  // kAlpha must be ignored when alpha != null

    // Keyed palette image: non-magenta palette[0] so unkeyed index 0 is valid; index 2 is keyed.
    uint16_t palette[4] = {0x1234, 0x07e0, 0xf800, 0x001f};
    uint8_t pal_indices[4] = {0, 1, 2, 3};
    zimg::Texture pal_keyed{};
    pal_keyed.width = 4;
    pal_keyed.height = 1;
    pal_keyed.width_again = 4;
    pal_keyed.pixels = pal_indices;
    pal_keyed.palette = palette;
    pal_keyed.palette_count = 4;
    pal_keyed.flags = zimg::kAlpha;  // key is palette index 2 (not color 0xf800)

    // Alpha-over-key palette image: includes opaque magenta (0xf81f) resolved via post-alpha path.
    uint16_t pal_with_magenta[4] = {0xf81f, 0x07e0, 0xf800, 0x001f};
    uint8_t pal_alpha[4] = {3, 4, 251, 255};
    zimg::Texture pal_alpha_img = pal_keyed;
    pal_alpha_img.palette = pal_with_magenta;
    pal_alpha_img.alpha = pal_alpha;  // alpha plane takes precedence over index key

    // Representative menu/lab green glow artwork: drawn as an ordinary alpha-blended Image.
    uint16_t glow_pixels[6] = {0x07e0, 0x07e0, 0x03e0, 0x07e0, 0x05e0, 0x07e0};
    uint8_t glow_alpha[6] = {0, 64, 140, 220, 252, 3};
    zimg::Texture glow_img{};
    glow_img.width = 3;
    glow_img.height = 2;
    glow_img.width_again = 3;
    glow_img.pixels = glow_pixels;
    glow_img.alpha = glow_alpha;
    glow_img.flags = zimg::kTwoBytes;

    zrndr::BlitRect neg_crop{-1, -1, 7, 2};
    auto draw_scene = [&] {
      zrndr::blit16(&alpha_img, 0, 0, 0xf800, nullptr);
      zrndr::blit16(&alpha_img, -2, 1, 0xffff, &neg_crop);
      zrndr::blit16(&pal_keyed, 1, 3, 2, nullptr);
      zrndr::blit16(&pal_alpha_img, 2, 4, 1, nullptr);
      zrndr::blit16(&glow_img, 5, 4, 0, nullptr);
    };

    auto baseline = initial;
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(baseline.data()), width, height, pitch_bytes, 6};
    draw_scene();

    auto shadow = initial;
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 6};

    std::fesetround(FE_DOWNWARD);
    std::feclearexcept(FE_ALL_EXCEPT);
    std::feraiseexcept(FE_OVERFLOW);
    const int expected_except = std::fetestexcept(FE_ALL_EXCEPT);

    hud.begin(shadow.data(), width, height, pitch_bytes, height * 2);
    draw_scene();
    // Mutate BOTH source and shadow buffer after callbacks but before finish() to prove owned snapshots.
    const auto shadow_after_draws = shadow;
    alpha_pixels[2] = 0x1111;
    glow_pixels[1] = 0xf800;
    std::fill(shadow.begin(), shadow.end(), uint16_t(0x0000));
    require(hud.finish(), "Alpha/palette/glow scene fell back instead of emitting GPU quads");
    require(std::fegetround() == FE_DOWNWARD &&
                std::fetestexcept(FE_ALL_EXCEPT) == expected_except,
            "Stage B alpha/palette/glow draws polluted guest FP state");
    alpha_pixels[2] = 0x001f;
    glow_pixels[1] = 0x07e0;

    require(shadow_after_draws == baseline,
            "Observer changed CPU shadow pixels for alpha/palette/glow blits");
    require(hud.frame_stats().resolved_regions > 0 && !hud.frame_stats().fallback,
            "Alpha blits did not record resolved regions");
    unsigned nearest_draws = 0;
    for (const auto& draw : recorder.draws) {
      if (draw.state.texture >= 0 && draw.state.filter == platform::TextureFilter::kNearest) {
        require(draw.state.sharp && draw.vertices.size() == 4 &&
                    draw.vertices[0].sx >= 0.f && draw.vertices[2].sx <= float(width) &&
                    draw.vertices[0].sy >= 0.f && draw.vertices[2].sy <= float(height),
                "Resolved region quad lacked nearest filter, sharp flag, or logical bounds");
        ++nearest_draws;
      }
    }
    require(nearest_draws == hud.frame_stats().resolved_regions,
            "Emitted nearest-filtered resolved quads did not match resolved_regions count");

    std::vector<uint32_t> replayed(size_t(width) * height);
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        replayed[size_t(y) * width + x] = expand_565(initial[size_t(y) * pitch_px + x]);
    replay_recorder_draws(recorder, width, height, replayed);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        require(replayed[size_t(y) * width + x] == expand_565(baseline[size_t(y) * pitch_px + x]),
                "Replayed GPU quads differed from expanded CPU RGB565 alpha/palette/glow output");
      }
    }

    // Separately verify that an unkeyed opaque magenta palette entry still triggers "unkeyed layer erase".
    {
      Recorder mag_recorder;
      sdlfe::GpuHud mag_hud(mag_recorder, options);
      auto mag_shadow = initial;
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(mag_shadow.data()), width, height,
                           pitch_bytes, 6};
      zimg::Texture mag_pal = pal_keyed;
      mag_pal.palette = pal_with_magenta;  // index 0 is 0xf81f, key is 2 -> unkeyed magenta
      mag_hud.begin(mag_shadow.data(), width, height, pitch_bytes, height * 2);
      zrndr::blit16(&mag_pal, 1, 3, 2, nullptr);
      require(!mag_hud.finish() &&
                  mag_hud.frame_stats().shadow_reasons.count("unkeyed layer erase") == 1 &&
                  mag_recorder.draws.empty(),
              "Unkeyed magenta palette entry did not trigger unkeyed layer erase fallback");
    }

    // Observation-only mode validates/counts resolved regions without allocating or uploading.
    Recorder obs_recorder;
    sdlfe::GpuHud obs_hud(obs_recorder, options);
    auto obs_shadow = initial;
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(obs_shadow.data()), width, height, pitch_bytes,
                         6};
    require(obs_hud.begin_observation(obs_shadow.data(), width, height, pitch_bytes, height * 2),
            "Observation did not start for alpha scene");
    draw_scene();
    require(obs_hud.finish() && !obs_hud.frame_stats().fallback &&
                obs_hud.frame_stats().resolved_regions == hud.frame_stats().resolved_regions &&
                obs_recorder.images.empty() && obs_recorder.draws.empty() &&
                obs_shadow == baseline,
            "Observation-only alpha scene allocated resources or differed from baseline");
  }

  // 1b. RGB555 alpha threshold (<= 7 skipped, >= 252 opaque) CPU result + GPU fallback check.
  {
    constexpr int width = 8, height = 2, pitch_bytes = 16;
    std::array<uint16_t, 16> initial{};
    initial.fill(0x7fff);
    uint16_t src555[8] = {0x7c00, 0x03e0, 0x001f, 0x7c1f, 0x03ff, 0x7fe0, 0x0000, 0x4210};
    uint8_t alpha555[8] = {0, 3, 4, 7, 8, 128, 251, 252};
    zimg::Texture tex555{};
    tex555.width = tex555.width_again = 8;
    tex555.height = 1;
    tex555.pixels = src555;
    tex555.alpha = alpha555;
    tex555.flags = zimg::kTwoBytes;

    auto baseline = initial;
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(baseline.data()), width, height, pitch_bytes, 5};
    zrndr::blit16(&tex555, 0, 0, 0, nullptr);
    // In RGB555 (format == 5), alphas 0, 3, 4, 7 are all <= 7 and must be skipped; 8..251 blend; 252 is opaque.
    require(baseline[0] == 0x7fff && baseline[1] == 0x7fff && baseline[2] == 0x7fff &&
                baseline[3] == 0x7fff && baseline[4] != 0x7fff && baseline[7] == 0x4210,
            "RGB555 CPU alpha thresholds (<=7 skipped, >=252 opaque) changed");

    auto shadow = initial;
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 5};
    hud.begin(shadow.data(), width, height, pitch_bytes, height);
    zrndr::blit16(&tex555, 0, 0, 0, nullptr);
    require(!hud.finish() && hud.frame_stats().fallback &&
                hud.frame_stats().shadow_reasons.count("RGB555 target") == 1 &&
                recorder.draws.empty() && shadow == baseline,
            "RGB555 alpha blit did not preserve exact CPU shadow and fall back cleanly");
  }

  // 2. Opaque full 16-bit copies across actual clipped dimensions (odd vs even clipped rows*width,
  //    width 1 odd/even heights, crops, y-clipping, non-full x-offset, and offscreen no-op).
  {
    struct FullCopyCase {
      int target_w;
      int target_h;
      int img_h;
      int dst_x;
      int dst_y;
      bool use_crop;
      zrndr::BlitRect crop;
    };
    const FullCopyCase cases[] = {
        {3, 3, 3, 0, 0, false, {}},               // 3x3 full = 9 px (odd -> copies 8, leaves 9th)
        {3, 3, 1, 0, 1, false, {}},               // 3x1 full at y=1 = 3 px (odd -> copies 2)
        {3, 3, 2, 0, 1, false, {}},               // 3x2 full at y=1 = 6 px (even -> copies all 6)
        {3, 4, 4, 0, 0, true, {0, 1, 3, 4}},      // 3x4 cropped to 3x3 = 9 px (odd -> copies 8)
        {3, 4, 4, 0, -2, false, {}},              // 3x4 clipped at y=-2 -> 3x2 = 6 px (even -> copies 6)
        {3, 4, 4, 0, -1, false, {}},              // 3x4 clipped at y=-1 -> 3x3 = 9 px (odd -> copies 8)
        {1, 3, 3, 0, 0, false, {}},               // 1x3 full = 3 px (odd, width 1 -> copies 2 rows)
        {1, 2, 2, 0, 0, false, {}},               // 1x2 full = 2 px (even, width 1 -> copies 2 rows)
        {1, 1, 1, 0, 0, false, {}},               // 1x1 full = 1 px (odd -> 0 dwords copied, no-op)
        {3, 3, 3, 1, 0, false, {}},               // x=1 clipped to 2x3 (not full -> copies all 6)
        {3, 3, 3, 0, 5, false, {}},               // completely offscreen (no-op)
    };
    for (const auto& tc : cases) {
      const int pitch_bytes = tc.target_w * 2;
      std::vector<uint16_t> initial(size_t(tc.target_w) * tc.target_h, 0x001f);
      std::vector<uint16_t> src_px(size_t(tc.target_w) * tc.img_h);
      for (size_t i = 0; i < src_px.size(); ++i) src_px[i] = uint16_t(0xf800u + i);
      zimg::Texture tex{};
      tex.width = tex.width_again = tc.target_w;
      tex.height = tc.img_h;
      tex.pixels = src_px.data();
      tex.flags = zimg::kTwoBytes;

      auto baseline = initial;
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(baseline.data()), uint32_t(tc.target_w),
                           uint32_t(tc.target_h), uint32_t(pitch_bytes), 6};
      zrndr::blit16(&tex, tc.dst_x, tc.dst_y, 0, tc.use_crop ? &tc.crop : nullptr);

      auto shadow = initial;
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), uint32_t(tc.target_w),
                           uint32_t(tc.target_h), uint32_t(pitch_bytes), 6};
      hud.begin(shadow.data(), tc.target_w, tc.target_h, pitch_bytes, tc.target_h);
      zrndr::blit16(&tex, tc.dst_x, tc.dst_y, 0, tc.use_crop ? &tc.crop : nullptr);
      const bool finished = hud.finish();
      const bool any_changed = baseline != initial;
      require(! hud.frame_stats().fallback && finished == any_changed,
              "Full/partial unkeyed blit unexpected fallback or empty-draw status");
      require(shadow == baseline, "Full/partial unkeyed blit shadow differed from baseline");

      std::vector<uint32_t> replayed(initial.size(), expand_565(0x001f));
      replay_recorder_draws(recorder, tc.target_w, tc.target_h, replayed);
      for (size_t i = 0; i < baseline.size(); ++i) {
        require(replayed[i] == expand_565(baseline[i]),
                "Replayed full/partial unkeyed blit mismatched CPU output");
      }
    }
  }

  // The opaque fast path copies contiguous words, including padding, rather
  // than rows. Keep it on the CPU until replay models that original quirk.
  {
    constexpr int width = 3, height = 3, pitch_pixels = 5;
    std::array<uint16_t, pitch_pixels * height> source_pixels{};
    for (size_t i = 0; i < source_pixels.size(); ++i)
      source_pixels[i] = uint16_t(0x2000 + i);
    zimg::Texture source{};
    source.width = width;
    source.width_again = pitch_pixels;
    source.height = height;
    source.pixels = source_pixels.data();
    source.flags = zimg::kTwoBytes;
    std::array<uint16_t, pitch_pixels * height> baseline{}, shadow{};
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(baseline.data()), width, height,
                         pitch_pixels * 2, 6};
    zrndr::blit16(&source, 0, 0, 0, nullptr);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height,
                         pitch_pixels * 2, 6};
    hud.begin(shadow.data(), width, height, pitch_pixels * 2, height);
    zrndr::blit16(&source, 0, 0, 0, nullptr);
    require(!hud.finish() && shadow == baseline && recorder.draws.empty() &&
                hud.frame_stats().shadow_reasons.count("padded full blit") == 1,
            "Padded opaque fast copy did not preserve CPU output and request fallback");
  }

  // 3. Ripple (interior, clipped + persistent scratch) and tint (MMX tail + scalar pair spill).
  {
    zvid::set_pixel_format(5, 6, 5);
    constexpr int width = 12, height = 10, pitch_bytes = 24;
    std::vector<uint16_t> initial(size_t(width) * height);
    for (size_t i = 0; i < initial.size(); ++i)
      initial[i] = uint16_t(((i * 7 & 31) << 11) | ((i * 11 & 63) << 5) | (i * 3 & 31));

    const int32_t clip_rect[4] = {1, 1, 10, 9};
    const int32_t tint_mmx_rect[4] = {1, 1, 8, 4};     // count = 7 -> MMX tints 4, leaves 3 tail
    const int32_t tint_scalar_rect[4] = {2, 5, 7, 7};  // count = 5 -> scalar tints (5>>1)+1 = 3 pairs = 6 px

    auto run_effects = [&](std::vector<uint16_t>& buf) {
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(buf.data()), uint32_t(width),
                           uint32_t(height),
                           uint32_t(pitch_bytes), 6};
      zrndr::set_finish_target(buf.data(), width, height, pitch_bytes);
      zrndr::ripple_state().scratch.assign(size_t(width) * height, 0x7befu);
      // Interior ripple
      zrndr::ripple(6, 5, 1, 3, 1, 2.0f, 0.5f, nullptr, zrndr::X87::k24);
      // Clipped ripple (reads outside clip preserve persistent scratch values)
      zrndr::ripple(2, 2, 1, 3, 2, 2.0f, 1.0f, clip_rect, zrndr::X87::k24);
      // No-op ripple (inner == outer)
      zrndr::ripple(5, 5, 2, 2, 1, 2.0f, 0.0f, nullptr, zrndr::X87::k24);
      // MMX tint
      zrndr::finish_machine().mmx = true;
      zrndr::finish_machine().format = 6;
      zrndr::tint(0xf800, tint_mmx_rect, 0.5, false);
      zrndr::finish();
      // Scalar tint (spills past count)
      zrndr::finish_machine().mmx = false;
      zrndr::tint(0x07e0, tint_scalar_rect, 0.25, false);
      zrndr::finish();
      zrndr::tint_clear();
      zrndr::finish_machine().mmx = true;
    };

    auto baseline = initial;
    run_effects(baseline);

    auto shadow = initial;
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 6};
    hud.begin(shadow.data(), width, height, pitch_bytes, height);
    run_effects(shadow);
    require(hud.finish(), "Ripple and tint sequence fell back instead of emitting GPU quads");
    require(shadow == baseline, "Observer changed ripple/tint CPU shadow");

    std::vector<uint32_t> replayed(size_t(width) * height);
    for (size_t i = 0; i < initial.size(); ++i) replayed[i] = expand_565(initial[i]);
    replay_recorder_draws(recorder, width, height, replayed);
    for (size_t i = 0; i < baseline.size(); ++i) {
      require(replayed[i] == expand_565(baseline[i]),
              "Replayed ripple/tint GPU quads differed from expanded CPU RGB565 output");
    }
  }

  // 4. Cursor draw, hotspot/center, screen-edge clipping, save-under grab, move and restore
  //    (including over unkeyed magenta 0xf81f background pixels, at 1x and scaled output height).
  {
    CursorTestHost test_host;
    ztwod::set_host(&test_host);
    constexpr int width = 8, height = 8, pitch_bytes = 16;
    std::vector<uint16_t> initial(size_t(width) * height);
    for (size_t i = 0; i < initial.size(); ++i) initial[i] = uint16_t(0x1000 + i * 17);
    initial[0] = 0xf81f;  // unkeyed magenta in background must not trigger layer erase on restore
    initial[size_t(4) * width + 4] = 0xf81f;

    uint16_t cursor_px[9] = {0,      0xffff, 0,      0xffff, 0xf800,
                             0xffff, 0,      0xffff, 0};
    zimg::Texture cursor_tex{};
    cursor_tex.width = cursor_tex.height = cursor_tex.width_again = 3;
    cursor_tex.pixels = cursor_px;
    cursor_tex.flags = zimg::kAlpha | zimg::kTwoBytes;

    auto run_cursor_sequence = [&](std::vector<uint16_t>& buf, sdlfe::GpuHud* hud,
                                   int output_height) {
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(buf.data()), uint32_t(width),
                           uint32_t(height),
                           uint32_t(pitch_bytes), 6};
      if (hud) hud->begin(buf.data(), width, height, pitch_bytes, output_height);
      ztwod::Cursor cursor(nullptr, 1);
      cursor.center = 1;  // hotspot at center (3/2 = 1, 1)
      cursor.set_cursor_image(&cursor_tex);
      // Frame 1: move to top-left edge (0, 0) -> top-left at (-1, -1), clipped to 2x2
      cursor.set_pos(0, 0);
      cursor.draw();
      // Frame 2: erase at (0, 0), move to interior (4, 4) -> top-left at (3, 3), draw
      cursor.erase();
      cursor.set_pos(4, 4);
      cursor.draw();
      // Frame 3: erase at (4, 4), move completely offscreen (-5, -5), draw & erase (no-op)
      cursor.erase();
      cursor.set_pos(-5, -5);
      cursor.erase();
      if (hud) require(hud->finish(), "Cursor sequence fell back instead of using GPU quads");
    };

    auto baseline = initial;
    run_cursor_sequence(baseline, nullptr, height);
    require(baseline == initial, "Cursor erase did not restore exact initial CPU canvas");

    for (int out_h : {height, height * 3}) {
      auto shadow = initial;
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      run_cursor_sequence(shadow, &hud, out_h);
      require(shadow == baseline, "Observed cursor sequence changed CPU shadow");
      // Verify emitted cursor draw and restore quad logical coordinates match at 1x and 3x density:
      // Draw 0: clipped cursor draw at (0,0)..(2,2)
      // Draw 1: clipped cursor restore at (0,0)..(2,2) (nearest filter)
      // Draw 2: interior cursor draw at (3,3)..(6,6)
      // Draw 3: interior cursor restore at (3,3)..(6,6) (nearest filter)
      require(recorder.draws.size() == 4, "Cursor sequence emitted unexpected draw count");
      require(recorder.draws[0].vertices[0].sx == 0.f && recorder.draws[0].vertices[0].sy == 0.f &&
                  recorder.draws[0].vertices[2].sx == 2.f && recorder.draws[0].vertices[2].sy == 2.f &&
                  recorder.draws[1].state.filter == platform::TextureFilter::kNearest &&
                  recorder.draws[1].vertices[0].sx == 0.f && recorder.draws[1].vertices[2].sx == 2.f &&
                  recorder.draws[2].vertices[0].sx == 3.f && recorder.draws[2].vertices[0].sy == 3.f &&
                  recorder.draws[2].vertices[2].sx == 6.f && recorder.draws[2].vertices[2].sy == 6.f &&
                  recorder.draws[3].state.filter == platform::TextureFilter::kNearest &&
                  recorder.draws[3].vertices[0].sx == 3.f && recorder.draws[3].vertices[2].sx == 6.f,
              "Cursor draw/restore logical quad coordinates or filter changed across output scales");

      std::vector<uint32_t> replayed(size_t(width) * height);
      for (size_t i = 0; i < initial.size(); ++i) replayed[i] = expand_565(initial[i]);
      replay_recorder_draws(recorder, width, height, replayed);
      for (size_t i = 0; i < baseline.size(); ++i) {
        require(replayed[i] == expand_565(baseline[i]),
                "Replayed cursor draw/restore sequence differed from CPU output");
      }
    }

    // A host that reports a crop wider than the save-under buffer (as if the buffer were sized
    // to a clipped area) must not make grab_at move rows past the end of that buffer: the
    // capture is left exactly as the host packed it.
    {
      struct OversizedCropHost : CursorTestHost {
        zimg::Texture* screen_grab_rect(int32_t, ztwod::Rect* r, zimg::Texture* into) override {
          if (!r || !into || !into->pixels) return nullptr;
          auto* pixels = static_cast<uint16_t*>(into->pixels);
          for (int32_t i = 0; i < into->pixel_count; ++i) pixels[i] = uint16_t(0x4000 + i);
          r->left += 1;
          r->top += 1;
          r->right += 2;  // two columns past the cursor, so past the buffer's row width
          return into;
        }
      } oversized_host;
      ztwod::set_host(&oversized_host);
      auto screen = initial;
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(screen.data()), width, height, pitch_bytes,
                           6};
      ztwod::Cursor cursor(nullptr, 1);
      cursor.set_cursor_image(&cursor_tex);
      cursor.set_pos(4, 4);
      bool capture_left_as_packed = cursor.under != nullptr;
      if (capture_left_as_packed) {
        const auto* pixels = static_cast<const uint16_t*>(cursor.under->pixels);
        for (int32_t i = 0; i < cursor.under->pixel_count; ++i)
          capture_left_as_packed = capture_left_as_packed && pixels[i] == uint16_t(0x4000 + i);
      }
      require(capture_left_as_packed,
              "Cursor grab_at relocated rows for a crop larger than the save-under buffer");
      ztwod::set_host(&test_host);
    }
  }

  // 5. Fallbacks: LayerCover active, RGB555 target, malformed regions, region allocation failure,
  //    region count & byte budget overflow, preflight failure, and bounded reason keys/diagnostics
  //    (<= 32 + "other", including first-use logging in observation mode without polluting lifetime stats).
  {
    constexpr int width = 8, height = 6, pitch_bytes = 16;
    std::array<uint16_t, 48> shadow{};
    shadow.fill(0x2222);

    // LayerCover active with resolved_region -> rejected and falls back.
    {
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      std::array<uint8_t, 48> cover_a{};
      std::array<uint16_t, 48> cover_c{};
      zrndr::layer_cover() = {cover_a.data(), cover_c.data(), 0xf81f};
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 6};
      hud.begin(shadow.data(), width, height, pitch_bytes, height);
      zrndr::observe_resolved_region(shadow.data(), 2, 2, pitch_bytes, "overlay resolved region");
      require(!hud.finish() &&
                  hud.frame_stats().shadow_reasons.count("overlay resolved region") == 1 &&
                  recorder.draws.empty(),
              "Resolved region allowed while LayerCover was active");
      zrndr::layer_cover() = {};
    }

    // Malformed regions (zero dimensions, bad pitch, out-of-bounds) and null/empty operation name.
    {
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 6};
      hud.begin_observation(shadow.data(), width, height, pitch_bytes, height);
      zrndr::observe_resolved_region(shadow.data(), 0, 2, pitch_bytes, "zero width");
      zrndr::observe_resolved_region(shadow.data(), 2, 0, pitch_bytes, nullptr);
      zrndr::observe_resolved_region(shadow.data(), 2, 2, pitch_bytes + 2, "bad pitch");
      zrndr::observe_resolved_region(shadow.data() + 7, 2, 1, pitch_bytes, "out of bounds");
      zrndr::observe_resolved_region(shadow.data(), 1, 1, pitch_bytes, nullptr);
      require(!hud.finish() && hud.frame_stats().shadow_reasons.count("zero width") == 1 &&
                  hud.frame_stats().shadow_reasons.count("unknown write") == 1 &&
                  hud.frame_stats().shadow_reasons.count("bad pitch") == 1 &&
                  hud.frame_stats().shadow_reasons.count("out of bounds") == 1 &&
                  hud.frame_stats().resolved_regions == 1,
              "Malformed resolved regions did not record fallback reasons");
    }

    // A region starting in row padding (pitch wider than the visible width) must be refused
    // before the unsigned width/height limits are computed, so it can never wrap into a huge
    // accepted size.
    {
      constexpr int padded_pitch_bytes = 20;  // 8 visible pixels + 2 padding pixels per row
      std::array<uint16_t, 60> padded{};
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(padded.data()), width, height,
                           padded_pitch_bytes, 6};
      // Observation mode keeps counting every refusal, so both padding starts are checked.
      const bool observing =
          hud.begin_observation(padded.data(), width, height, padded_pitch_bytes, height);
      zrndr::observe_resolved_region(padded.data() + 8, 1, 1, padded_pitch_bytes, "row padding");
      zrndr::observe_resolved_region(padded.data() + 19, 1, 1, padded_pitch_bytes, "row padding");
      const bool observed_drawing = hud.finish();
      const auto& reasons = hud.frame_stats().shadow_reasons;
      const auto padding_reason = reasons.find("row padding");
      const bool both_refused = padding_reason != reasons.end() && padding_reason->second == 2;
      require(observing && !observed_drawing && both_refused &&
                  hud.frame_stats().resolved_regions == 0 && recorder.draws.empty(),
              "Resolved region starting in row padding was not refused");
    }

    // Resolved region texture allocation failure (Recorder::allocation_fails) falls back cleanly
    // without throwing out of blit16 and without leaving partial draws.
    {
      Recorder failing_recorder;
      failing_recorder.allocation_fails = true;
      sdlfe::GpuHud hud(failing_recorder, options);
      auto alpha_shadow = shadow;
      uint16_t src_px[4] = {0xf800, 0x07e0, 0x001f, 0xffff};
      uint8_t src_al[4] = {128, 128, 128, 128};
      zimg::Texture alpha_tex{};
      alpha_tex.width = alpha_tex.width_again = 2;
      alpha_tex.height = 2;
      alpha_tex.pixels = src_px;
      alpha_tex.alpha = src_al;
      alpha_tex.flags = zimg::kTwoBytes;

      auto expected_shadow = shadow;
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(expected_shadow.data()), width, height,
                           pitch_bytes, 6};
      zrndr::blit16(&alpha_tex, 0, 0, 0, nullptr);

      zrndr::target2d() = {reinterpret_cast<uint8_t*>(alpha_shadow.data()), width, height,
                           pitch_bytes, 6};
      hud.begin(alpha_shadow.data(), width, height, pitch_bytes, height);
      zrndr::blit16(&alpha_tex, 0, 0, 0, nullptr);
      require(!hud.finish() && hud.frame_stats().fallback &&
                  hud.frame_stats().shadow_reasons.count("texture allocation failed") == 1 &&
                  failing_recorder.draws.empty() && alpha_shadow == expected_shadow,
              "Resolved region texture allocation failure threw mid-blit or left partial draws");
    }

    // Per-frame resolved region count budget (kMaxFrameResolvedRegions = 4096) and byte budget
    // (kMaxFrameResolvedBytes = 32 MiB) tested via observation without GPU allocations.
    {
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 6};
      require(hud.begin_observation(shadow.data(), width, height, pitch_bytes, height),
              "Observation did not start for region count budget test");
      for (uint64_t i = 0; i < sdlfe::GpuHud::kMaxFrameResolvedRegions; ++i) {
        zrndr::observe_resolved_region(shadow.data(), 1, 1, pitch_bytes, "alpha blit");
      }
      require(!hud.frame_stats().fallback &&
                  hud.frame_stats().resolved_regions == sdlfe::GpuHud::kMaxFrameResolvedRegions,
              "Resolved region count budget failed before reaching kMaxFrameResolvedRegions");
      zrndr::observe_resolved_region(shadow.data(), 1, 1, pitch_bytes, "alpha blit");
      require(!hud.finish() && hud.frame_stats().fallback &&
                  hud.frame_stats().shadow_reasons.count("resolved region budget exceeded") == 1 &&
                  recorder.images.empty() && recorder.draws.empty(),
              "Exceeding kMaxFrameResolvedRegions did not trigger resolved region budget exceeded");

      // Byte budget: 1024x1024 target (4 MiB per full resolved region); 8 regions = 32 MiB ok, 9th fails.
      constexpr int big_w = 1024, big_h = 1024, big_pitch = 2048;
      uint16_t dummy_base = 0;
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(&dummy_base), big_w, big_h, big_pitch, 6};
      require(hud.begin_observation(&dummy_base, big_w, big_h, big_pitch, big_h),
              "Observation did not start for byte budget test");
      for (int i = 0; i < 8; ++i) {
        zrndr::observe_resolved_region(&dummy_base, big_w, big_h, big_pitch, "alpha blit");
      }
      require(!hud.frame_stats().fallback && hud.frame_stats().resolved_regions == 8,
              "32 MiB resolved region byte budget rejected within-budget regions");
      zrndr::observe_resolved_region(&dummy_base, 1, 1, big_pitch, "alpha blit");
      require(!hud.finish() && hud.frame_stats().fallback &&
                  hud.frame_stats().shadow_reasons.count("resolved region budget exceeded") == 1,
              "Exceeding 32 MiB resolved region byte budget did not fall back");
    }

    // Preflight failure in finish() catches exception and selects fallback before submitting draws.
    {
      Recorder recorder;
      recorder.preflight_throws = true;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes, 6};
      hud.begin(shadow.data(), width, height, pitch_bytes, height);
      zrndr::observe_resolved_region(shadow.data(), 2, 2, pitch_bytes, "alpha blit");
      require(!hud.finish() && hud.frame_stats().fallback &&
                  hud.frame_stats().shadow_reasons.count("texture preflight failed") == 1 &&
                  recorder.draws.empty(),
              "Preflight exception in GpuHud::finish escaped or submitted partial draws");
      require(recorder.hud_preflights == 1, "HUD preflight route not used");
    }

    // Bounded reason keys (<= 32 distinct reasons + "other") and once-per-reason stderr diagnostic
    // across both observation_only and normal HUD frames, without observation polluting lifetime stats.
    {
      Recorder recorder;
      StderrCapture capture(directory / "bounded-reasons.log");
      {
        sdlfe::GpuHud hud(recorder, options);
        zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes,
                             6};
        // First, observe an unknown reason twice across two observed frames: must log once,
        // and must NOT enter lifetime compatibility counters printed at destructor.
        for (int pass = 0; pass < 2; ++pass) {
          require(hud.begin_observation(shadow.data(), width, height, pitch_bytes, height),
                  "Observation did not start");
          zrndr::observe_framebuffer_write(shadow.data(), "observed_only_reason");
          require(!hud.finish(), "Observed unknown write did not fall back");
        }
        // Now trigger 40 distinct reasons in normal mode: 31 new reasons + "other" (since 1 slot
        // in logged_shadow_reasons_ was used by "observed_only_reason").
        for (int i = 0; i < 40; ++i) {
          hud.begin(shadow.data(), width, height, pitch_bytes, height);
          const std::string reason = "synthetic_reason_" + std::to_string(i);
          zrndr::observe_framebuffer_write(shadow.data(), reason.c_str());
          require(!hud.finish(), "Synthetic reason did not fall back");
        }
        // Repeat reason 0 and an overflow reason to ensure neither prints a second time.
        hud.begin(shadow.data(), width, height, pitch_bytes, height);
        zrndr::observe_framebuffer_write(shadow.data(), "synthetic_reason_0");
        require(!hud.finish(), "Repeated reason 0 did not fall back");

        hud.begin_observation(shadow.data(), width, height, pitch_bytes, height);
        for (int i = 0; i < 40; ++i) {
          const std::string reason = "obs_reason_" + std::to_string(i);
          zrndr::observe_framebuffer_write(shadow.data(), reason.c_str());
        }
        require(!hud.finish() && hud.frame_stats().shadow_reasons.size() == 33 &&
                    hud.frame_stats().shadow_reasons.at("other") == 8,
                "Per-frame shadow_reasons map exceeded 32 keys + other");
      }
      const std::string log_text = capture.text();
      size_t first_use_lines = 0;
      for (size_t pos = 0;
           (pos = log_text.find("GPU HUD: using native shadow composition for ", pos)) !=
           std::string::npos;
           pos += 45) {
        ++first_use_lines;
      }
      require(first_use_lines == 33,
              "First-use fallback diagnostic log was not bounded to 32 reasons + other");
      require(
          log_text.find("GPU HUD: using native shadow composition for observed_only_reason\n") !=
              std::string::npos,
          "Observation mode did not log first-use diagnostic for unknown write");
      require(log_text.find("GPU HUD compatibility: observed_only_reason") == std::string::npos,
              "Observation mode polluted in-mission lifetime compatibility counters");
    }
  }
}
void text_checks(const char* fonts) {
  const auto saved = zutl::mounts();
  zutl::mounts() = {};
  zutl::mount(fonts);
  zvid::set_pixel_format(5, 6, 5);
  sdlfe::SdlTwodHost host(nullptr, nullptr, nullptr);
  host.enable_hud_text(true);
  auto* image = host.image_new(64, 32);
  image->flags |= zimg::kAlpha;
  std::fill_n(static_cast<uint16_t*>(image->pixels), 64 * 32, uint16_t(0xf81f));
  const auto font = host.CreateFontA(-16, 0, 0, 0, 400, 0, 0, 0, 0, 4, 0, 1, 0, "Arial");
  require(font != 0, "Text fixture font is unavailable");
  const auto dc = host.image_dc(image);
  host.SelectObject(dc, font);
  host.SetTextColor(dc, 0x0000ff);
  host.SetBkMode(dc, 1);
  ztwod::Rect clip{4, 4, 40, 24};
  host.DrawTextA(dc, "MW3", -1, &clip, 0);
  const auto enhanced = host.hud_text_image(image, 3, 0xf81f);
  require(enhanced && enhanced->width == 192 && enhanced->height == 96,
          "HUD text was not rasterized at output density");
  unsigned antialiased = 0, opaque = 0;
  for (unsigned y = 0; y < 96; ++y)
    for (unsigned x = 0; x < 192; ++x) {
      const auto pixel = enhanced->pixels[y * 192 + x];
      if (x < 12 || x >= 120 || y < 12 || y >= 72)
        require(pixel == 0, "Enhanced text escaped native clip");
      const unsigned alpha = pixel >> 24;
      antialiased += alpha > 0 && alpha < 255;
      opaque += alpha == 255;
      require((pixel & 0xffff00) == 0 && (pixel & 255) == alpha,
              "Enhanced glyph lost premultiplied red");
    }
  require(antialiased > 0 && opaque > 0, "Enhanced glyph lacks antialiased coverage");
  host.DrawTextA(dc, "MW3", -1, &clip, 0);
  require(host.hud_text_image(image, 3, 0xf81f) == enhanced,
          "Unchanged native text accumulated recipes");
  {
    // The same text over another background is another picture.
    auto* label = host.image_new(64, 32);
    const auto label_dc = host.image_dc(label);
    host.SelectObject(label_dc, font);
    host.SetTextColor(label_dc, 0x0000ff);
    host.SetBkMode(label_dc, 1);
    const auto background_pixel = [&](uint16_t background) {
      std::fill_n(static_cast<uint16_t*>(label->pixels), 64 * 32, background);
      host.DrawTextA(label_dc, "MW3", -1, &clip, 0);
      const auto drawn = host.hud_text_image(label, 3, 0xf81f);
      require(drawn != nullptr, "Label has no HD text");
      return drawn->pixels[0];
    };
    const uint32_t first_background = background_pixel(0x001f);
    require(background_pixel(0x07e0) != first_background,
            "HD text kept the background of an earlier label");
    host.DeleteDC(label_dc);
    host.texture_free(label);
  }
  {
    const auto previous_target = zrndr::target2d();
    Recorder recorder;
    sdlfe::HudOptions options;
    options.mode = "core-critical";
    std::array<uint16_t, 64 * 32> shadow{};
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), 64, 32, 64 * 2, 6};
    sdlfe::GpuHud hud(recorder, options);
    // Text is enabled, yet observation must not rasterise it and must keep the guest's FP state.
    const int previous_round = std::fegetround();
    std::fesetround(FE_DOWNWARD);
    std::feclearexcept(FE_ALL_EXCEPT);
    std::feraiseexcept(FE_INVALID);
    const int previous_flags = std::fetestexcept(FE_ALL_EXCEPT);
    require(hud.begin_observation(shadow.data(), 64, 32, 64 * 2, 96), "Observation did not start");
    zrndr::blit16(image, 0, 0, 0xf81f, nullptr);
    require(hud.finish(), "Recorded menu text did not pass observation");
    require(std::fegetround() == FE_DOWNWARD && std::fetestexcept(FE_ALL_EXCEPT) == previous_flags,
            "Menu text observation changed the guest FP state");
    std::feclearexcept(FE_ALL_EXCEPT);
    std::fesetround(previous_round);
    require(hud.frame_stats().images == 1 && hud.frame_stats().text_hits == 0,
            "Observation counted or rasterised menu text");
    require(recorder.draws.empty() && recorder.images.empty() && !zrndr::draw_observer(),
            "Menu text observation submitted GPU draws, allocated textures or left a stale observer");
    zrndr::target2d() = previous_target;
  }
  {
      // #1415: a label whose text changes refills its texture, so the HUD's reserved texture set
      // stays the same and the game does not wait for the render worker.
      const auto previous_target = zrndr::target2d();
      ztwod::Host &previous_host = ztwod::host();
      ztwod::set_host(&host);
      Recorder recorder;
      recorder.updates_allowed = true;
      sdlfe::HudOptions options;
      options.mode = "core-critical";
      std::array<uint16_t, 64 * 32> canvas{};
      zrndr::target2d() = {reinterpret_cast<uint8_t *>(canvas.data()), 64, 32, 64 * 2, 6};
      auto *label = host.image_new(64, 32);
      label->flags |= zimg::kAlpha;
      const auto label_dc = host.image_dc(label);
      host.SelectObject(label_dc, font);
      host.SetTextColor(label_dc, 0x0000ff);
      host.SetBkMode(label_dc, 1);
      {
          sdlfe::GpuHud hud(recorder, options);
          const auto draw_label = [&](const char *text) {
              std::fill_n(static_cast<uint16_t *>(label->pixels), 64 * 32, uint16_t(0xf81f));
              ztwod::Rect bounds{4, 4, 60, 24};
              host.DrawTextA(label_dc, text, -1, &bounds, 0);
              hud.begin(canvas.data(), 64, 32, 64 * 2, 96);
              zrndr::blit16(label, 0, 0, 0xf81f, nullptr);
              recorder.draws.clear();
              require(hud.finish() && hud.frame_stats().text_hits == 1,
                      "Label was not drawn as HD text");
              return recorder.draws.back().state.texture;
          };
          const auto first = draw_label("1.30");
          const auto first_pixels = recorder.last_upload;
          require(draw_label("1.31") == first && recorder.updates == 1 &&
                      recorder.images.size() == 1 && recorder.last_upload != first_pixels,
                  "Changed label text did not refill its texture");
          require(draw_label("1.31") == first && recorder.updates == 1,
                  "Unchanged label text was uploaded again");
          require(recorder.released.empty(), "Changed label text released a texture");

          // Once the cache has evicted the label's texture, new text needs a new one.
          hud.begin(canvas.data(), 64, 32, 64 * 2, 96);
          hud.set_resource_cache_limits(0, 0);
          hud.finish(); // false, because this frame drew nothing
          require(hud.cached_resource_count() == 0 && recorder.released.size() == 1,
                  "Label texture was not evicted");
          hud.set_resource_cache_limits(16, 1024 * 1024);
          draw_label("1.32");
          require(recorder.updates == 1 && recorder.images.size() == 2,
                  "Label refilled a texture that the cache had released");
      }
      require(recorder.released.size() == 2, "Label texture leaked or was released twice");
      host.DeleteDC(label_dc);
      host.texture_free(label);
      ztwod::set_host(&previous_host);
      zrndr::target2d() = previous_target;
  }
  {
    // HD text stands in for a label's own image, so that image is only needed once HD text stops.
    // At one output pixel per native pixel it does, without any change to the label.
    const auto previous_target = zrndr::target2d();
    ztwod::Host& previous_host = ztwod::host();
    ztwod::set_host(&host);
    std::array<uint16_t, 64 * 32> canvas{};
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(canvas.data()), 64, 32, 64 * 2, 6};
    sdlfe::HudOptions options;
    options.mode = "core-critical";
    {
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options);
      const auto draw_label = [&](int output_height) {
        hud.begin(canvas.data(), 64, 32, 64 * 2, output_height);
        zrndr::blit16(image, 0, 0, 0xf81f, nullptr);
        recorder.draws.clear();
        require(hud.finish(), "Label was not drawn");
        return recorder.image_records.at(size_t(recorder.draws.at(0).state.texture));
      };
      require(draw_label(96).width == 192 && draw_label(96).width == 192 &&
                  hud.source_reads() == 1,
              "Unchanged label with HD text was read again");
      const auto native = draw_label(32);
      require(native.width == 64 && native.height == 32 && hud.source_reads() == 2,
              "Label did not return to its own image");
      require(draw_label(32).width == 64 && hud.source_reads() == 2,
              "Unchanged label without HD text was read again");
    }
    ztwod::set_host(&previous_host);
    zrndr::target2d() = previous_target;
  }
  host.SetTextColor(dc, 0xff0000);
  host.DrawTextA(dc, "MW3", -1, &clip, 0);
  host.SetTextColor(dc, 0x0000ff);
  host.DrawTextA(dc, "MW3", -1, &clip, 0);
  const auto repainted = host.hud_text_image(image, 3, 0xf81f);
  require(
      repainted && std::count(repainted->pixels.begin(), repainted->pixels.end(), 0xff0000ff) > 10,
      "Intervening text paint changed recipe order");
  static_cast<uint16_t*>(image->pixels)[0] = 0;
  require(!host.hud_text_image(image, 3, 0xf81f),
          "Stale text replaced externally changed native pixels");
  {
    // #962: a shadowed font draws its shadow one native pixel off (here red), then the text
    // (green). At density 3 the HD shadow must sit one output pixel from the text, not three, and
    // the text itself must not move.
    struct Extent {
      int left = 1 << 20, top = 1 << 20, right = -1, bottom = -1;
    };
    struct Call {
      ztwod::Rect rect;
      uint32_t colour;
      const char* text;
    };
    // Draws the calls into a fresh image and measures where each colour is the stronger one.
    auto draw = [&](std::initializer_list<Call> calls, int height, Extent& red, Extent& green) {
      auto* image = host.image_new(64, height);
      image->flags |= zimg::kAlpha;
      std::fill_n(static_cast<uint16_t*>(image->pixels), 64 * height, uint16_t(0xf81f));
      const auto image_dc = host.image_dc(image);
      host.SelectObject(image_dc, font);
      host.SetBkMode(image_dc, 1);
      for (Call call : calls) {
        host.SetTextColor(image_dc, call.colour);
        host.DrawTextA(image_dc, call.text, -1, &call.rect, 0);
      }
      const auto hd = host.hud_text_image(image, 3, 0xf81f);
      require(hd && hd->width == 192 && int(hd->height) == height * 3,
              "Shadowed HUD text was not rasterized");
      for (int y = 0; y < height * 3; ++y)
        for (int x = 0; x < 192; ++x) {
          const uint32_t pixel = hd->pixels[size_t(y) * 192 + x];
          const unsigned r = pixel & 255, g = (pixel >> 8) & 255, alpha = pixel >> 24;
          if (alpha < 128 || r == g) continue;
          Extent& extent = r > g ? red : green;
          extent.left = std::min(extent.left, x);
          extent.top = std::min(extent.top, y);
          extent.right = std::max(extent.right, x);
          extent.bottom = std::max(extent.bottom, y);
        }
      host.DeleteDC(image_dc);
      host.texture_free(image);
    };
    auto report = [](const char* name, const Extent& red, const Extent& green) {
      std::fprintf(stderr, "%s: shadow %d,%d-%d,%d text %d,%d-%d,%d\n", name, red.left, red.top,
                   red.right, red.bottom, green.left, green.top, green.right, green.bottom);
    };
    const uint32_t shadow_red = 0x0000ff, text_green = 0x00ff00;
    Extent alone_red, alone;
    draw({{{4, 4, 40, 24}, text_green, "MW3"}}, 32, alone_red, alone);
    // Down and right (gauge_shadow): the text stays where it was drawn alone.
    Extent red, green;
    draw({{{5, 5, 41, 25}, shadow_red, "MW3"},
          {{4, 4, 40, 24}, text_green, "MW3"}},
         32, red, green);
    bool ok = red.right - green.right == 1 && red.bottom - green.bottom == 1 &&
              green.right == alone.right && green.bottom == alone.bottom &&
              green.left == alone.left && green.top == alone.top;
    if (!ok) report("down-right", red, green);
    require(ok, "HD text shadow was not drawn one output pixel from its text");
    // Up and left (FontText's default -1, -1 moves the text rect instead).
    red = green = {};
    draw({{{4, 4, 40, 24}, shadow_red, "MW3"},
          {{5, 5, 41, 25}, text_green, "MW3"}},
         32, red, green);
    ok = green.left - red.left == 1 && green.top - red.top == 1;
    if (!ok) report("up-left", red, green);
    require(ok, "Up-left HD text shadow was not drawn one output pixel from its text");
    // A clip tight against the glyphs: the shadow's clip moves with it, so it still shows one
    // output pixel past the clipped text.
    red = green = {};
    draw({{{5, 5, 23, 25}, shadow_red, "MW3"},
          {{4, 4, 22, 24}, text_green, "MW3"}},
         32, red, green);
    ok = green.right == 22 * 3 - 1 && red.right == 22 * 3;
    if (!ok) report("tight clip", red, green);
    require(ok, "Clipped HD text shadow did not keep its clip one output pixel from the text");
    // Two lines: all shadow lines are drawn first, then the text lines.
    red = green = {};
    draw({{{5, 5, 61, 45}, shadow_red, "MW3\nMW3"}, {{4, 4, 60, 44}, text_green, "MW3\nMW3"}}, 48,
         red, green);
    ok = red.right - green.right == 1 && red.bottom - green.bottom == 1 &&
         green.top - red.top == -1;
    if (!ok) report("two lines", red, green);
    require(ok, "Multi-line HD text shadow was not paired line by line");
    // Repainted without clearing (shadow, text, shadow, text): a text line is never taken for
    // the shadow of the next shadow line, so no text shows past the shadow.
    red = green = {};
    draw({{{5, 5, 41, 25}, shadow_red, "MW3"},
          {{4, 4, 40, 24}, text_green, "MW3"},
          {{5, 5, 41, 25}, shadow_red, "MW3"},
          {{4, 4, 40, 24}, text_green, "MW3"}},
         32, red, green);
    // Drawing each glyph twice strengthens its faint anti-aliased edge pixels, so the extents can
    // grow by a pixel; the defect this guards against drew a text line two output pixels past
    // where it was drawn alone. The text must never reach past that, and the shadow still shows.
    ok = green.right <= alone.right && green.bottom <= alone.bottom &&
         red.right > alone.right && red.bottom > alone.bottom;
    if (!ok) report("repaint", red, green);
    require(ok, "Repainted HD text shadow paired a text line as a shadow");
  }
  host.DeleteDC(dc);
  host.DeleteObject(font);
  host.texture_free(image);
  zutl::mounts() = saved;
}

void part1_live_menu_checks(const std::filesystem::path& directory) {
  ScopedStageBGlobals globals_guard;
  CursorTestHost test_host;
  ztwod::set_host(&test_host);
  zvid::set_pixel_format(5, 6, 5);

  class LiveMenuRecorder : public Recorder {
   public:
    unsigned updates = 0;
    unsigned creates = 0;
    unsigned preflights = 0;
    unsigned clears = 0;
    unsigned presents = 0;
    bool fail_next_create = false;
    bool throw_next_preflight = false;
    const sdlfe::FrameShape* current_shape = nullptr;
    void set_shape(const sdlfe::FrameShape* s) override { current_shape = s; }
    int32_t create_texture(int width, int height, const uint8_t* pixels, uint8_t type) override {
      ++creates;
      if (fail_next_create) {
        fail_next_create = false;
        return -1;
      }
      return Recorder::create_texture(width, height, pixels, type);
    }
    void update_texture(int32_t handle, int width, int height, const uint8_t* pixels) override {
      auto& image = images.at(size_t(handle));
      require(image.size() == size_t(width) * height,
              "Live menu updated a texture at the wrong size");
      std::memcpy(image.data(), pixels, image.size() * 4);
      image_records.at(size_t(handle)).pixels = image;
      ++updates;
    }
    void prepare_canvas_textures(const std::vector<int32_t>& textures) override {
      ++preflights;
      require(!textures.empty(), "Live menu preflighted an empty texture list");
      if (throw_next_preflight) {
        throw_next_preflight = false;
        throw std::runtime_error("Synthetic live menu preflight failure");
      }
    }
    void clear(bool, uint8_t, uint8_t, uint8_t) override {
      ++clears;
      draws.clear();
    }
    void present() override { ++presents; }
  };

  struct EnvGuard {
    std::string name;
    std::string old_value;
    bool had_old = false;
    explicit EnvGuard(const char* key) : name(key) {
      if (const char* v = SDL_getenv(key)) {
        had_old = true;
        old_value = v;
      }
    }
    void set(const char* val) {
      if (val)
        SDL_setenv_unsafe(name.c_str(), val, 1);
      else
        SDL_unsetenv_unsafe(name.c_str());
    }
    ~EnvGuard() {
      if (had_old)
        SDL_setenv_unsafe(name.c_str(), old_value.c_str(), 1);
      else
        SDL_unsetenv_unsafe(name.c_str());
    }
  } env_guard("MW3_MENU_GPU");
  env_guard.set(nullptr);

  // 1. Primitive-by-primitive and combined menu CPU-vs-replay equality at 1x and 3x output scales,
  //    including opaque magenta (0xf81f) validity in menu mode and scaled pixel strips.
  {
    constexpr int width = 16, height = 12, pitch_bytes = 32;
    std::vector<uint16_t> bg_pixels(size_t(width) * height);
    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
        bg_pixels[size_t(y) * width + x] =
            uint16_t(((x + 2) << 11) | (((y * 2 + 5) & 63) << 5) | ((x + y) & 31));
    zimg::Texture bg_tex{};
    bg_tex.width = bg_tex.width_again = width;
    bg_tex.height = height;
    bg_tex.pixels = bg_pixels.data();
    bg_tex.flags = zimg::kTwoBytes;

    // Unkeyed image containing opaque magenta 0xf81f (valid in menus, not a layer erase).
    uint16_t unkeyed_px[4] = {0xf81f, 0x07e0, 0x001f, 0xffff};
    zimg::Texture unkeyed_tex{};
    unkeyed_tex.width = unkeyed_tex.width_again = 2;
    unkeyed_tex.height = 2;
    unkeyed_tex.pixels = unkeyed_px;
    unkeyed_tex.flags = zimg::kTwoBytes;

    // Keyed 16-bit image.
    uint16_t keyed_px[4] = {0x0000, 0xf800, 0xffe0, 0x0000};
    zimg::Texture keyed_tex{};
    keyed_tex.width = keyed_tex.width_again = 2;
    keyed_tex.height = 2;
    keyed_tex.pixels = keyed_px;
    keyed_tex.flags = zimg::kAlpha | zimg::kTwoBytes;

    // Palette-keyed image (key is index 1, includes opaque magenta at index 2).
    uint16_t pal_colors[4] = {0x07ff, 0x1234, 0xf81f, 0xf800};
    uint8_t pal_idx[4] = {0, 1, 2, 3};
    zimg::Texture pal_tex{};
    pal_tex.width = pal_tex.width_again = 2;
    pal_tex.height = 2;
    pal_tex.pixels = pal_idx;
    pal_tex.palette = pal_colors;
    pal_tex.palette_count = 4;
    pal_tex.flags = zimg::kAlpha;

    // Alpha-plane image (triggers per-row resolved_region snapshots for 4..251).
    uint16_t alpha_px[6] = {0xf800, 0x07e0, 0x001f, 0xffff, 0xf81f, 0x07ff};
    uint8_t alpha_al[6] = {0, 3, 64, 180, 252, 255};
    zimg::Texture alpha_tex{};
    alpha_tex.width = alpha_tex.width_again = 3;
    alpha_tex.height = 2;
    alpha_tex.pixels = alpha_px;
    alpha_tex.alpha = alpha_al;
    alpha_tex.flags = zimg::kTwoBytes;

    // Cursor image.
    uint16_t cursor_px[9] = {0, 0xffff, 0, 0xffff, 0xf800, 0xffff, 0, 0xffff, 0};
    zimg::Texture cursor_tex{};
    cursor_tex.width = cursor_tex.height = cursor_tex.width_again = 3;
    cursor_tex.pixels = cursor_px;
    cursor_tex.flags = zimg::kAlpha | zimg::kTwoBytes;

    const int32_t tint_rect[4] = {1, 8, 9, 11};

    auto run_primitive_case = [&](int kind, std::vector<uint16_t>& buf) {
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(buf.data()), uint32_t(width),
                           uint32_t(height),
                           uint32_t(pitch_bytes), 6};
      zrndr::set_finish_target(buf.data(), width, height, pitch_bytes);
      // Quadrant background blits covering the 16x12 canvas.
      zrndr::BlitRect q0{0, 0, 8, 6}, q1{8, 0, 16, 6}, q2{0, 6, 8, 12}, q3{8, 6, 16, 12};
      zrndr::blit16(&bg_tex, 0, 0, 0, &q0);
      zrndr::blit16(&bg_tex, 8, 0, 0, &q1);
      zrndr::blit16(&bg_tex, 0, 6, 0, &q2);
      zrndr::blit16(&bg_tex, 8, 6, 0, &q3);

      if (kind == 0 || kind == 6) {
        zrndr::blit16(&unkeyed_tex, 1, 1, 0, nullptr);
        zrndr::blit16(&keyed_tex, 4, 1, 0x0000, nullptr);
        zrndr::blit16(&pal_tex, 7, 1, 1, nullptr);
      }
      if (kind == 1 || kind == 6) {
        zrndr::blit16(&alpha_tex, 10, 1, 0, nullptr);
      }
      if (kind == 2 || kind == 6) {
        zrndr::line16(1, 4, 6, 4, 0xf81f);  // opaque magenta line in menu
        zrndr::line16(2, 5, 5, 7, 0xffff);
      }
      if (kind == 3 || kind == 6) {
        zrndr::span_state().dest = zrndr::target2d().base + 6 * pitch_bytes + 8 * 2;
        zrndr::span_fill16(0xf81f, 4);  // opaque magenta span in menu
        zrndr::span_state().dest = zrndr::target2d().base + 7 * pitch_bytes + 8 * 2;
        zrndr::span_fill16(0x07e0, 5);
      }
      if (kind == 4 || kind == 6) {
        zrndr::ripple_state().scratch.assign(size_t(width) * height, 0x0000u);
        zrndr::ripple(5, 6, 1, 3, 1, 2.0f, 0.5f, nullptr, zrndr::X87::k24);
        zrndr::finish_machine().mmx = true;
        zrndr::finish_machine().format = 6;
        zrndr::tint(0x001f, tint_rect, 0.5, false);
        zrndr::finish();
        zrndr::tint_clear();
      }
      if (kind == 5 || kind == 6) {
        ztwod::Cursor cursor(nullptr, 1);
        cursor.center = 1;
        cursor.set_cursor_image(&cursor_tex);
        cursor.set_pos(3, 3);
        cursor.draw();
        cursor.erase();
        cursor.set_pos(12, 9);
        cursor.draw();
      }
    };

    sdlfe::HudOptions hud_opts;
    hud_opts.mode = "core-critical";
    hud_opts.text = false;

    for (int kind = 0; kind <= 6; ++kind) {
      std::vector<uint16_t> baseline(size_t(width) * height, 0);
      run_primitive_case(kind, baseline);

      for (int scale : {1, 3}) {
        std::vector<uint16_t> shadow(size_t(width) * height, 0);
        LiveMenuRecorder recorder;
        sdlfe::GpuHud hud(recorder, hud_opts);
        require(hud.begin_menu(shadow.data(), width, height, pitch_bytes, height * scale, false),
                "GpuHud::begin_menu failed to start for menu primitive check");
        run_primitive_case(kind, shadow);
        require(shadow == baseline,
                "Live menu recording altered CPU shadow buffer pixels");
        require(hud.seal_menu() && hud.menu_sealed() && !hud.frame_stats().fallback,
                "GpuHud::seal_menu failed or fell back on valid menu primitive fixture");
        require(recorder.draws.empty(),
                "GpuHud::seal_menu submitted draws before present_16 clear");

        const int out_w = width * scale, out_h = height * scale;
        const platform::MenuBackgroundLayerRect dest{0.f, 0.f, float(out_w), float(out_h)};
        require(hud.submit_menu(&dest, true), "GpuHud::submit_menu failed on sealed menu");
        require(!hud.menu_sealed() && !recorder.draws.empty(),
                "GpuHud::submit_menu left menu sealed or emitted no draws");

        std::vector<uint32_t> replayed(size_t(out_w) * out_h, expand_565(0));
        replay_recorder_draws(recorder, out_w, out_h, replayed);
        for (int y = 0; y < out_h; ++y) {
          for (int x = 0; x < out_w; ++x) {
            const uint16_t expected_565 =
                baseline[size_t(y / scale) * width + size_t(x / scale)];
            if (replayed[size_t(y) * out_w + x] != expand_565(expected_565))
              std::fprintf(stderr,
                           "Menu replay: kind=%d scale=%d at %d,%d expected=%08x actual=%08x\n",
                           kind, scale, x, y, expand_565(expected_565),
                           replayed[size_t(y) * out_w + x]);
            require(replayed[size_t(y) * out_w + x] == expand_565(expected_565),
                    "Replayed live menu GPU draws mismatched CPU output at 1x or 3x scale");
          }
        }
      }
    }

    // 2. Idle frame cache stability: two identical menu frames must perform zero creates and
    //    zero updates on the second frame, and budget eviction must never evict current-frame
    //    references.
    {
      LiveMenuRecorder idle_recorder;
      sdlfe::GpuHud hud(idle_recorder, hud_opts);
      std::vector<uint16_t> shadow(size_t(width) * height, 0);

      require(hud.begin_menu(shadow.data(), width, height, pitch_bytes, height, false),
              "Idle check frame 1 failed to begin");
      run_primitive_case(6, shadow);
      require(hud.seal_menu() && hud.submit_menu(nullptr, true),
              "Idle check frame 1 failed to seal or submit");
      const unsigned creates_after_frame_1 = idle_recorder.creates;
      const unsigned updates_after_frame_1 = idle_recorder.updates;
      require(creates_after_frame_1 > 0 && updates_after_frame_1 == 0,
              "Idle check frame 1 did not create initial textures");

      std::fill(shadow.begin(), shadow.end(), uint16_t(0));
      require(hud.begin_menu(shadow.data(), width, height, pitch_bytes, height, false),
              "Idle check frame 2 failed to begin");
      run_primitive_case(6, shadow);
      require(hud.seal_menu() && hud.submit_menu(nullptr, true),
              "Idle check frame 2 failed to seal or submit");
      require(idle_recorder.creates == creates_after_frame_1 &&
                  idle_recorder.updates == updates_after_frame_1 &&
                  idle_recorder.released.empty(),
              "Equal idle menu frame created, updated, or evicted GPU textures");

      // Budget protection: limit cache to 4 resources, then emit 6 distinct resolved regions in
      // one frame. None of the 6 current-frame references may be evicted during that frame.
      LiveMenuRecorder budget_recorder;
      sdlfe::GpuHud budget_hud(budget_recorder, hud_opts);
      budget_hud.set_resource_cache_limits(4, 1024 * 1024);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), width, height, pitch_bytes,
                           6};
      require(budget_hud.begin_menu(shadow.data(), width, height, pitch_bytes, height, false),
              "Budget check frame 1 failed to begin");
      for (int i = 0; i < 6; ++i) {
        shadow[size_t(i)] = uint16_t(0x1000 + i * 111);
        zrndr::observe_resolved_region(shadow.data() + i, 1, 1, pitch_bytes, "budget region");
      }
      require(budget_hud.cached_resource_count() == 6 && budget_recorder.released.empty(),
              "Resource cache budget evicted a texture referenced in the current frame");
      require(budget_hud.seal_menu() && budget_hud.submit_menu(nullptr, true),
              "Budget check frame 1 failed to submit");

      // Next frame: emit 1 new distinct region; older unreferenced entries must now be evicted
      // down to the limit of 4.
      require(budget_hud.begin_menu(shadow.data(), width, height, pitch_bytes, height, false),
              "Budget check frame 2 failed to begin");
      require(budget_hud.cached_resource_count() == 4 && budget_recorder.released.size() == 2,
              "Resource cache did not evict prior-frame excess down to budget at frame boundary");
      shadow[0] = uint16_t(0x7777);
      zrndr::observe_resolved_region(shadow.data(), 1, 1, pitch_bytes, "budget region");
      require(budget_hud.cached_resource_count() == 4 && budget_recorder.released.size() == 3,
              "Resource cache did not evict oldest prior-frame entry on new insertion");
      require(budget_hud.seal_menu() && budget_hud.submit_menu(nullptr, true),
              "Budget check frame 2 failed to submit");
    }

    // 3. Full SdlScreen2D live GPU menu lifecycle with HD background quad, skipping original
    //    background blits, bypassing the 3-map Stage C classifier, and verifying fallbacks.
    {
      const auto hd_path = directory / "live-menu-background.rgb";
      std::ofstream file(hd_path, std::ios::binary);
      const uint8_t header[24] = {'M', 'W', 'H', 'D', 'B', 'G', '1', 0, 32, 0, 0, 0,
                                  24,  0,   0,   0,   16,  0,   0,   0, 12, 0, 0, 0};
      std::vector<uint8_t> hd_rgb(32 * 24 * 3);
      for (size_t i = 0; i < 32 * 24; ++i) {
        hd_rgb[i * 3 + 0] = uint8_t((i * 5) & 0xff);
        hd_rgb[i * 3 + 1] = uint8_t((i * 9 + 40) & 0xff);
        hd_rgb[i * 3 + 2] = uint8_t((i * 13 + 80) & 0xff);
      }
      file.write(reinterpret_cast<const char*>(header), sizeof header);
      file.write(reinterpret_cast<const char*>(hd_rgb.data()), hd_rgb.size());
      file.close();

      zrndr::set_menu_background_source(&bg_tex);
      sdlfe::HudOptions screen_opts;
      screen_opts.mode = "core-critical";
      screen_opts.text = false;
      screen_opts.menu_background = hd_path.string();
      sdlfe::FrameShape shape;
      shape.fit = true;
      shape.frame_w = width;
      shape.frame_h = height;

      LiveMenuRecorder screen_recorder;
      sdlfe::SdlScreen2D screen(&screen_recorder, screen_opts, nullptr, &shape);
      require(screen_recorder.creates == 1,
              "SdlScreen2D did not upload HD background texture once at construction");

      std::vector<uint16_t> frame_buf(size_t(width) * height, 0);
      auto draw_full_menu_frame = [&]() {
        screen_recorder.draws.clear();
        zrndr::begin_menu_background_frame();
        std::fill(frame_buf.begin(), frame_buf.end(), uint16_t(0));
        screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
        run_primitive_case(6, frame_buf);
        screen.finish_menu_observation();
      };
      auto require_current_shadow = [&]() {
        require(screen_recorder.draws.size() == 1,
                "Rejected menu frame did not use one complete shadow texture");
        const int handle = screen_recorder.draws.front().state.texture;
        require(handle >= 0, "Rejected menu frame has no shadow texture");
        const auto& uploaded = screen_recorder.image_records.at(size_t(handle));
        require(uploaded.width == width && uploaded.height == height,
                "Rejected menu frame uploaded the wrong shadow dimensions");
        for (size_t index = 0; index < frame_buf.size(); ++index) {
          const uint32_t pixel = uploaded.pixels[index];
          // The compatibility upload expands channels by bit replication. Recovering 565
          // checks exact shadow contents independently of the GPU path's 8-bit expansion.
          const uint16_t native = uint16_t(((pixel & 255) >> 3) << 11 |
                                            (((pixel >> 8) & 255) >> 2) << 5 |
                                            (((pixel >> 16) & 255) >> 3));
          require((pixel >> 24) == 255 && native == frame_buf[index],
                  "Rejected menu frame uploaded a blank, stale or inferred shadow pixel");
        }
      };

      // The escape hatch MW3_MENU_GPU=0 keeps the legacy Stage C path.
      env_guard.set("0");
      draw_full_menu_frame();
      require(!zrndr::draw_observer() && !shape.menu_layout_active,
              "MW3_MENU_GPU=0 enabled live menu recording or active menu layout");
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      // Stage C draws the repeating HD image, then one pass per map the frame needs (#391: two
      // to six). Every map pass samples a frame-sized map clamped and unfiltered, which the live
      // path's foreground quads need not do.
      bool stage_c_map_passes = screen_recorder.draws.size() >= 2 &&
                                screen_recorder.draws.size() <= 7 &&
                                screen_recorder.draws[0].state.address_u == 1;
      for (size_t draw = 1; draw < screen_recorder.draws.size(); ++draw) {
        const auto& state = screen_recorder.draws[draw].state;
        if (state.address_u != 3 || state.filter != platform::TextureFilter::kNearest)
          stage_c_map_passes = false;
      }
      require(stage_c_map_passes && !shape.menu_layout_active,
              "MW3_MENU_GPU=0 did not keep the legacy Stage C menu background composition");

      for (const char* off_value : {"off", "false", "no", "OFF", "False"}) {
        env_guard.set(off_value);
        draw_full_menu_frame();
        require(!zrndr::draw_observer() && !shape.menu_layout_active,
                "An explicit MW3_MENU_GPU off value enabled live menu recording or menu layout");
        screen.cancel_menu_observation();
      }

      // An unrecognised value does not count as "off": only an explicit off value disables it.
      env_guard.set("invalid");
      draw_full_menu_frame();
      require(shape.menu_layout_active,
              "An unrecognised MW3_MENU_GPU value turned the default live GPU menu off");
      screen.cancel_menu_observation();

      // Live GPU menu replay and the shared menu layout are the default (MW3_MENU_GPU unset).
      env_guard.set(nullptr);
      draw_full_menu_frame();
      require(shape.menu_layout_active,
              "Unset MW3_MENU_GPU did not mark shared FrameShape::menu_layout_active by default");
      // finish_menu_observation sealed the command list without drawing before present_16 clear.
      require(screen_recorder.draws.empty(),
              "finish_menu_observation drew before present_16 cleared the frame");
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      // Draw 0 must be the HD background quad (texture 0, linear filter, repeat address mode),
      // followed by the ordered foreground primitives (> 1 draw total, and NOT the 4-pass
      // multiply/additive classifier maps).
      require(screen_recorder.draws.size() > 4 && screen_recorder.draws[0].state.texture == 0 &&
                  screen_recorder.draws[0].state.filter == platform::TextureFilter::kLinear &&
                  screen_recorder.draws[0].state.address_u == 1 &&
                  !screen_recorder.draws[1].state.multiply &&
                  !screen_recorder.draws[2].state.additive && shape.menu_layout_active,
              "Live GPU menu did not draw HD background quad followed by ordered foreground quads");
      // GameEngine::video_flip also calls this after present through its cleanup scope.
      screen.cancel_menu_observation();
      require(shape.menu_layout_active,
              "Engine flip cleanup changed the input transform of the visible menu");

      const unsigned creates_after_live_1 = screen_recorder.creates;
      const unsigned updates_after_live_1 = screen_recorder.updates;
      draw_full_menu_frame();
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(screen_recorder.creates == creates_after_live_1 &&
                  screen_recorder.updates == updates_after_live_1,
              "Second identical live GPU menu frame created or updated textures");

      // 3a. Escape hatch MW3_MENU_GPU=0 forces legacy path and clears menu_layout_active;
      //     MW3_MENU_GPU=1 re-enables live path.
      env_guard.set("0");
      draw_full_menu_frame();
      require(!zrndr::draw_observer() && !shape.menu_layout_active,
              "MW3_MENU_GPU=0 still attached a live menu draw observer or kept menu_layout_active");
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(!shape.menu_layout_active,
              "MW3_MENU_GPU=0 present_16 enabled menu_layout_active");
      env_guard.set("1");
      draw_full_menu_frame();
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(screen_recorder.draws.size() > 4 && !screen_recorder.draws[1].state.multiply &&
                  shape.menu_layout_active,
              "MW3_MENU_GPU=1 did not use the live GPU menu replay path");

      // 3a'. The live begin path opts each recorded menu frame into HD menu stage D, so text and
      //      sprites are drawn from output-scale sources. GpuHud reports that state through
      //      wants_source_alpha_images(), which is true only while stage D is active.
      screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      require(zrndr::draw_observer() && zrndr::draw_observer()->wants_source_alpha_images(),
              "Live GPU menu begin did not opt the frame into HD menu stage D");
      screen.cancel_menu_observation();

      // 3a''. The game's menus redraw without clearing the canvas, so most live menu frames are
      //       never recorded. Such a frame must keep the Stage C HD background rather than
      //       falling back to the bare native canvas.
      screen_recorder.draws.clear();
      zrndr::begin_menu_background_frame();
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(frame_buf.data()), width, height, pitch_bytes,
                           6};
      zrndr::blit16(&bg_tex, 0, 0, 0, nullptr);
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(screen_recorder.draws.size() >= 2 &&
                  screen_recorder.draws[0].state.address_u == 1 &&
                  screen_recorder.draws[1].state.address_u == 3,
              "Unrecorded live menu frame lost the Stage C HD background");

      // 3b. Late background blit after a foreground draw is rejected rather than reordered,
      //     falling back to the complete CPU frame (1 draw) while keeping menu_layout_active.
      zrndr::begin_menu_background_frame();
      std::fill(frame_buf.begin(), frame_buf.end(), uint16_t(0));
      screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(frame_buf.data()), width, height, pitch_bytes,
                           6};
      zrndr::blit16(&unkeyed_tex, 1, 1, 0, nullptr);
      zrndr::blit16(&bg_tex, 0, 0, 0, nullptr);  // late background blit after foreground!
      screen.finish_menu_observation();
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(screen_recorder.draws.size() == 1 && shape.menu_layout_active,
              "Late menu background blit after foreground was reordered instead of falling back");
      require_current_shadow();

      // 3c. Partial background blit (does not cover full frame) is rejected and falls back cleanly.
      zrndr::begin_menu_background_frame();
      std::fill(frame_buf.begin(), frame_buf.end(), uint16_t(0));
      screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(frame_buf.data()), width, height, pitch_bytes,
                           6};
      zrndr::BlitRect half_rect{0, 0, width / 2, height};
      zrndr::blit16(&bg_tex, 0, 0, 0, &half_rect);
      zrndr::blit16(&unkeyed_tex, 1, 1, 0, nullptr);
      screen.finish_menu_observation();
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(screen_recorder.draws.size() == 1 && shape.menu_layout_active,
              "Partial menu background blit did not select safe CPU fallback");
      require_current_shadow();

      // 3d. Unknown write mid-frame selects complete current CPU frame fallback before drawing.
      zrndr::begin_menu_background_frame();
      std::fill(frame_buf.begin(), frame_buf.end(), uint16_t(0));
      screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      run_primitive_case(0, frame_buf);
      zrndr::observe_framebuffer_write(frame_buf.data(), "unsupported menu effect");
      frame_buf[5 * width + 3] = 0x1234;
      screen.finish_menu_observation();
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(screen_recorder.draws.size() == 1 && shape.menu_layout_active,
              "Unknown menu framebuffer write did not fall back to a single CPU frame draw");
      require_current_shadow();
      const unsigned fallback_creates = screen_recorder.creates;
      const unsigned fallback_updates = screen_recorder.updates;
      zrndr::begin_menu_background_frame();
      std::fill(frame_buf.begin(), frame_buf.end(), uint16_t(0));
      screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      run_primitive_case(0, frame_buf);
      zrndr::observe_framebuffer_write(frame_buf.data(), "unsupported menu effect");
      frame_buf[5 * width + 3] = 0x1234;
      screen.finish_menu_observation();
      screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require_current_shadow();
      require(screen_recorder.creates == fallback_creates &&
                  screen_recorder.updates == fallback_updates,
              "Equal idle CPU fallback frame uploaded another texture");

      // 3e. Lifecycle cancellation: begin_overlay_16 preempts an active menu recording without
      //     observer competition and resets menu_layout_active, and --cc-menu-background-renderer
      //     cpu forces CPU composition with menu_layout_active false.
      zrndr::begin_menu_background_frame();
      screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      require(zrndr::draw_observer() != nullptr && shape.menu_layout_active,
              "Live menu recording did not attach observer or set menu_layout_active");
      screen.begin_overlay_16(frame_buf.data(), width, height, pitch_bytes);
      require(!shape.menu_layout_active,
              "begin_overlay_16 did not clear menu_layout_active on mission overlay preemption");
      screen.cancel_overlay_16();
      require(zrndr::draw_observer() == nullptr && !shape.menu_layout_active,
              "Overlay preemption left a dangling draw observer or stale menu_layout_active");

      sdlfe::HudOptions cpu_opts = screen_opts;
      cpu_opts.menu_background_renderer = "cpu";
      env_guard.set("1");
      LiveMenuRecorder cpu_recorder;
      sdlfe::SdlScreen2D cpu_screen(&cpu_recorder, cpu_opts, nullptr, &shape);
      zrndr::begin_menu_background_frame();
      cpu_screen.begin_menu_observation(frame_buf.data(), width, height, pitch_bytes);
      require(zrndr::draw_observer() == nullptr && !shape.menu_layout_active,
              "--cc-menu-background-renderer cpu did not disable live GPU menu recording");
      run_primitive_case(0, frame_buf);
      cpu_screen.finish_menu_observation();
      cpu_screen.present_16(frame_buf.data(), width, height, pitch_bytes, true);
      require(cpu_recorder.draws.size() == 1 && !shape.menu_layout_active,
              "--cc-menu-background-renderer cpu did not use single-pass CPU composition");

      // 3f. GameEngine + SdlScreen2D frame-boundary integration (no video_clear, repeated
      //     full redraw+flip, partial foreground/background redraw over persistent canvas,
      //     empty idle flip, unknown write, recovery on subsequent full redraw, and clean
      //     engine destructor detach).
      {
        env_guard.set("1");
        zrndr::set_menu_background_source(&bg_tex);
        LiveMenuRecorder engine_recorder;
        sdlfe::FrameShape engine_shape;
        engine_shape.fit = true;
        engine_shape.frame_w = width;
        engine_shape.frame_h = height;
        sdlfe::SdlScreen2D engine_screen(&engine_recorder, screen_opts, nullptr, &engine_shape);

        auto draw_engine_primitives = [&](int kind, mech3::GameEngine& engine) {
          uint16_t* const target_pixels = engine.buffer16();
          require(target_pixels != nullptr &&
                      zrndr::target2d().base == reinterpret_cast<uint8_t*>(target_pixels) &&
                      int(zrndr::target2d().width) == width &&
                      int(zrndr::target2d().height) == height &&
                      int(zrndr::target2d().pitch) == pitch_bytes,
                  "GameEngine::video_lock did not bind zrndr::target2d to engine.buffer16()");
          zrndr::BlitRect q0{0, 0, 8, 6}, q1{8, 0, 16, 6}, q2{0, 6, 8, 12}, q3{8, 6, 16, 12};
          zrndr::blit16(&bg_tex, 0, 0, 0, &q0);
          zrndr::blit16(&bg_tex, 8, 0, 0, &q1);
          zrndr::blit16(&bg_tex, 0, 6, 0, &q2);
          zrndr::blit16(&bg_tex, 8, 6, 0, &q3);
          if (kind == 0 || kind == 6) {
            zrndr::blit16(&unkeyed_tex, 1, 1, 0, nullptr);
            zrndr::blit16(&keyed_tex, 4, 1, 0x0000, nullptr);
            zrndr::blit16(&pal_tex, 7, 1, 1, nullptr);
          }
          if (kind == 1 || kind == 6) {
            zrndr::blit16(&alpha_tex, 10, 1, 0, nullptr);
          }
          if (kind == 2 || kind == 6) {
            zrndr::line16(1, 4, 6, 4, 0xf81f);
            zrndr::line16(2, 5, 5, 7, 0xffff);
          }
          if (kind == 3 || kind == 6) {
            zrndr::span_state().dest = zrndr::target2d().base + 6 * pitch_bytes + 8 * 2;
            zrndr::span_fill16(0xf81f, 4);
            zrndr::span_state().dest = zrndr::target2d().base + 7 * pitch_bytes + 8 * 2;
            zrndr::span_fill16(0x07e0, 5);
          }
          if (kind == 4 || kind == 6) {
            zrndr::ripple_state().scratch.assign(size_t(width) * height, 0x0000u);
            zrndr::ripple(5, 6, 1, 3, 1, 2.0f, 0.5f, nullptr, zrndr::X87::k24);
            zrndr::finish_machine().mmx = true;
            zrndr::finish_machine().format = 6;
            zrndr::tint(0x001f, tint_rect, 0.5, false);
            zrndr::finish();
            zrndr::tint_clear();
          }
          if (kind == 5 || kind == 6) {
            ztwod::Cursor cursor(nullptr, 1);
            cursor.center = 1;
            cursor.set_cursor_image(&cursor_tex);
            cursor.set_pos(3, 3);
            cursor.draw();
            cursor.erase();
            cursor.set_pos(12, 9);
            cursor.draw();
          }
        };

        auto require_engine_shadow = [&](mech3::GameEngine& engine, const char* context) {
          require(engine_recorder.draws.size() == 1, context);
          const int handle = engine_recorder.draws.front().state.texture;
          require(handle >= 0, context);
          const auto& uploaded = engine_recorder.image_records.at(size_t(handle));
          require(uploaded.width == width && uploaded.height == height, context);
          const uint16_t* const expected_buf = engine.buffer16();
          for (size_t index = 0; index < size_t(width) * height; ++index) {
            const uint32_t pixel = uploaded.pixels[index];
            const uint16_t native = uint16_t(((pixel & 255) >> 3) << 11 |
                                             (((pixel >> 8) & 255) >> 2) << 5 |
                                             (((pixel >> 16) & 255) >> 3));
            require((pixel >> 24) == 255 && native == expected_buf[index], context);
          }
        };

        struct ScreenRectGuard {
          mech3::Rect saved_display = mech3::display();
          mech3::Rect saved_render = mech3::render();
          ScreenRectGuard(int32_t w, int32_t h) {
            mech3::rect_set_origin(mech3::display(), 0, 0);
            mech3::rect_set_size(mech3::display(), w, h);
            mech3::rect_set_origin(mech3::render(), 0, 0);
            mech3::rect_set_size(mech3::render(), w, h);
          }
          ~ScreenRectGuard() {
            mech3::display() = saved_display;
            mech3::render() = saved_render;
          }
        } screen_rect_guard(width, height);

        {
          mech3::Platform engine_platform;
          engine_platform.screen = &engine_screen;
          engine_platform.render = &engine_recorder;
          mech3::GameEngine engine(engine_platform, "mech3.exe -nofmv");
          engine.quiet = true;
          // Allocate the 16x12 menu canvas via public video_open (never calling video_clear).
          engine_recorder.flush();
          engine.video_open(0, 1, 0, 0);
          require(zrndr::draw_observer() != nullptr &&
                      zrndr::draw_observer()->wants_source_alpha_images() &&
                      engine_shape.menu_layout_active,
                  "GameEngine::video_open did not arm live menu observation and Stage D");

          // Frame 1: full menu redraw + flip WITHOUT video_clear.
          ztwod::Cursor persistent_cursor(nullptr, 1);
          persistent_cursor.center = 1;
          persistent_cursor.set_cursor_image(&cursor_tex);

          engine_recorder.draws.clear();
          engine.video_lock();
          draw_engine_primitives(6, engine);
          persistent_cursor.set_pos(10, 8);
          persistent_cursor.draw();
          engine.video_unlock();
          engine.video_flip(0, 0, 0, 0);
          require(engine_recorder.draws.size() > 4 &&
                      engine_recorder.draws[0].state.texture == 0 &&
                      engine_recorder.draws[0].state.filter == platform::TextureFilter::kLinear &&
                      engine_recorder.draws[0].state.address_u == 1 &&
                      !engine_recorder.draws[1].state.multiply &&
                      !engine_recorder.draws[2].state.additive &&
                      engine_shape.menu_layout_active,
                  "Frame 1 without video_clear did not replay live GPU menu draw list");
          require(zrndr::draw_observer() != nullptr &&
                      zrndr::draw_observer()->wants_source_alpha_images(),
                  "GameEngine::video_flip did not re-arm live menu observation and Stage D for frame 2");

          // Frame 2: repeated identical full redraw + flip without video_clear must engage live
          // GPU replay with zero texture creates or updates.
          const unsigned creates_after_f1 = engine_recorder.creates;
          const unsigned updates_after_f1 = engine_recorder.updates;
          engine_recorder.draws.clear();
          engine.video_lock();
          persistent_cursor.erase();
          require(zrndr::draw_observer() != nullptr &&
                      zrndr::draw_observer()->wants_source_alpha_images(),
                  "Prefix cursor erase disarmed live menu observation");
          draw_engine_primitives(6, engine);
          persistent_cursor.draw();
          engine.video_unlock();
          engine.video_flip(0, 0, 0, 0);
          require(engine_recorder.draws.size() > 4 &&
                      engine_recorder.draws[0].state.texture == 0 &&
                      !engine_recorder.draws[1].state.multiply &&
                      engine_shape.menu_layout_active,
                  "Frame 2 without video_clear did not replay live GPU menu draw list");
          require(engine_recorder.creates == creates_after_f1 &&
                      engine_recorder.updates == updates_after_f1,
                  "Repeated unchanged full menu redraw caused per-frame texture churn");

          // Frame 3: partial foreground-only redraw over the persistent canvas (no background redraw,
          // no video_clear). Must NOT replay only the partial sprite over a blank/background-only
          // frame; must present the exact complete current CPU shadow (retaining prior pixels plus
          // the new sprite).
          const uint16_t retained_corner = engine.buffer16()[size_t(height - 1) * width + (width - 1)];
          engine_recorder.draws.clear();
          engine.video_lock();
          persistent_cursor.erase();
          zrndr::blit16(&unkeyed_tex, 2, 2, 0, nullptr);
          engine.video_unlock();
          require(engine.buffer16()[2 * width + 2] == unkeyed_px[0] &&
                      engine.buffer16()[size_t(height - 1) * width + (width - 1)] == retained_corner,
                  "Persistent engine canvas lost retained pixels during partial foreground redraw");
          engine.video_flip(0, 0, 0, 0);
          require_engine_shadow(
              engine,
              "Partial foreground menu redraw did not present the complete current CPU shadow");

          // Frame 4: partial background redraw (only left half of background + foreground sprite)
          // over the persistent canvas must also fall back to the exact complete current CPU shadow.
          engine_recorder.draws.clear();
          engine.video_lock();
          zrndr::BlitRect left_half{0, 0, width / 2, height};
          zrndr::blit16(&bg_tex, 0, 0, 0, &left_half);
          zrndr::blit16(&keyed_tex, 3, 2, 0x0000, nullptr);
          engine.video_unlock();
          engine.video_flip(0, 0, 0, 0);
          require_engine_shadow(
              engine,
              "Partial background menu redraw did not present the complete current CPU shadow");

          // Frame 5: empty idle flip (no draws at all between flips) must present the complete
          // current CPU shadow with zero texture creates or updates.
          const unsigned creates_after_f4 = engine_recorder.creates;
          const unsigned updates_after_f4 = engine_recorder.updates;
          engine_recorder.draws.clear();
          engine.video_lock();
          engine.video_unlock();
          engine.video_flip(0, 0, 0, 0);
          require_engine_shadow(
              engine,
              "Empty idle menu flip did not present the complete current CPU shadow");
          require(engine_recorder.creates == creates_after_f4 &&
                      engine_recorder.updates == updates_after_f4,
                  "Empty idle menu flip caused texture churn on unchanged CPU shadow");

          // Frame 6: unknown framebuffer write mid-frame falls back to complete current CPU shadow.
          engine_recorder.draws.clear();
          engine.video_lock();
          draw_engine_primitives(0, engine);
          zrndr::observe_framebuffer_write(engine.buffer16(), "unsupported menu effect");
          engine.buffer16()[5 * width + 3] = 0x1234;
          engine.video_unlock();
          engine.video_flip(0, 0, 0, 0);
          require_engine_shadow(
              engine,
              "Unknown framebuffer write in GameEngine menu frame did not present complete CPU shadow");

          // Frame 7: subsequent full redraw without video_clear recovers live GPU replay and Stage D
          // immediately without creating or updating cached foreground textures.
          const unsigned creates_before_recovery = engine_recorder.creates;
          const unsigned updates_before_recovery = engine_recorder.updates;
          engine_recorder.draws.clear();
          engine.video_lock();
          require(zrndr::draw_observer() != nullptr &&
                      zrndr::draw_observer()->wants_source_alpha_images(),
                  "Recovery frame was not armed with live menu observer and Stage D");
          draw_engine_primitives(6, engine);
          engine.video_unlock();
          engine.video_flip(0, 0, 0, 0);
          require(engine_recorder.draws.size() > 4 &&
                      engine_recorder.draws[0].state.texture == 0 &&
                      engine_recorder.draws[0].state.filter == platform::TextureFilter::kLinear &&
                      engine_recorder.draws[0].state.address_u == 1 &&
                      !engine_recorder.draws[1].state.multiply &&
                      !engine_recorder.draws[2].state.additive &&
                      engine_shape.menu_layout_active,
                  "Full menu redraw after partial/fallback frames did not recover live GPU replay");
          require(engine_recorder.creates == creates_before_recovery &&
                      engine_recorder.updates == updates_before_recovery,
                  "Recovered full menu redraw churned already-cached GPU textures");
          require(zrndr::draw_observer() != nullptr,
                  "Post-flip boundary before engine destruction did not have active observer");
        }
        require(zrndr::draw_observer() == nullptr,
                "GameEngine destructor left a dangling global zrndr draw observer");
      }

      env_guard.set(nullptr);
      zrndr::set_menu_background_source(nullptr);
    }
  }

  // 4. Uniform centered 4:3 menu layout (square native pixels anchored at centered 640x480
  //    dialog_origin) and shared SdlInput / SdlZinHost / SdlScreen2D policy across 640x480 and
  //    wide 1147x480 native menu canvases, resizes, fit=false, mission transitions, env=0/unset/cpu,
  //    and unknown-write native fallback.
  {
    struct LayoutCase {
      int frame_w, frame_h;
      int canvas_w, canvas_h;
      int win_w, win_h;
      bool fit;
      float expected_dialog_x, expected_dialog_y, expected_dialog_w, expected_dialog_h;
    };
    const LayoutCase cases[] = {
        {640, 480, 0, 0, 1280, 960, true, 0.f, 0.f, 1280.f, 960.f},
        {640, 480, 0, 0, 1920, 1080, true, 240.f, 0.f, 1440.f, 1080.f},
        {640, 480, 0, 0, 3440, 1440, true, 760.f, 0.f, 1920.f, 1440.f},
        {3440, 1440, 1147, 480, 3440, 1440, true, 760.f, 0.f, 1920.f, 1440.f},
        {3440, 1440, 1147, 480, 1920, 1080, true, 240.f, 0.f, 1440.f, 1080.f},
        {1147, 480, 0, 0, 3440, 1440, true, 760.f, 0.f, 1920.f, 1440.f},
        {3440, 1440, 1147, 480, 3440, 1440, false, 760.f, 0.f, 1920.f, 1440.f},
    };
    for (const auto& lc : cases) {
      sdlfe::FrameShape shape;
      shape.frame_w = lc.frame_w;
      shape.frame_h = lc.frame_h;
      shape.canvas_w = lc.canvas_w;
      shape.canvas_h = lc.canvas_h;
      shape.fit = lc.fit;
      shape.menu_layout_active = true;

      const int client_width = shape.client_w();
      const int client_height = shape.client_h();
      const int dialog_width =
          client_width < sdlfe::kMenuLogicalWidth ? client_width : sdlfe::kMenuLogicalWidth;
      const int dialog_height =
          client_height < sdlfe::kMenuLogicalHeight ? client_height : sdlfe::kMenuLogicalHeight;
      const int dialog_origin_x = (client_width - dialog_width) / 2;
      const int dialog_origin_y = (client_height - dialog_height) / 2;
      const float expected_scale = lc.expected_dialog_w / float(dialog_width);

      const auto menu_fit = sdlfe::menu_fit_rect(float(lc.win_w), float(lc.win_h), shape);
      require(std::fabs(menu_fit.x - (lc.expected_dialog_x - float(dialog_origin_x) * expected_scale)) <
                      1e-4f &&
                  std::fabs(menu_fit.y - (lc.expected_dialog_y - float(dialog_origin_y) * expected_scale)) <
                      1e-4f &&
                  std::fabs(menu_fit.w - float(client_width) * expected_scale) < 1e-4f &&
                  std::fabs(menu_fit.h - float(client_height) * expected_scale) < 1e-4f,
              "menu_fit_rect did not expand full canvas uniformly around centered 4:3 dialog_origin");

      // One native pixel horizontally and vertically must have the exact same output scale.
      const float scale_x = menu_fit.w / float(client_width);
      const float scale_y = menu_fit.h / float(client_height);
      require(std::fabs(scale_x - scale_y) < 1e-5f &&
                  std::fabs(scale_x - expected_scale) < 1e-5f,
              "menu_fit_rect horizontal and vertical native pixel scales were not uniform");

      // Central 640x480 dialog origin and opposite corner map to the expected centered 4:3 window rect.
      float dialog_wx0 = 0.f, dialog_wy0 = 0.f, dialog_wx1 = 0.f, dialog_wy1 = 0.f;
      sdlfe::menu_frame_to_window(float(dialog_origin_x), float(dialog_origin_y), float(lc.win_w),
                                  float(lc.win_h), shape, &dialog_wx0, &dialog_wy0);
      sdlfe::menu_frame_to_window(float(dialog_origin_x + dialog_width),
                                  float(dialog_origin_y + dialog_height), float(lc.win_w),
                                  float(lc.win_h), shape, &dialog_wx1, &dialog_wy1);
      require(std::fabs(dialog_wx0 - lc.expected_dialog_x) < 1e-4f &&
                  std::fabs(dialog_wy0 - lc.expected_dialog_y) < 1e-4f &&
                  std::fabs(dialog_wx1 - (lc.expected_dialog_x + lc.expected_dialog_w)) < 1e-4f &&
                  std::fabs(dialog_wy1 - (lc.expected_dialog_y + lc.expected_dialog_h)) < 1e-4f,
              "Centered 640x480 dialog bounds did not map to centered 4:3 window rectangle");

      int cur_win_w = lc.win_w, cur_win_h = lc.win_h;
      bool in_mission_state = false;
      sdlfe::SdlInput input;
      input.shape = &shape;
      input.window_size = [&](int* w, int* h) {
        *w = cur_win_w;
        *h = cur_win_h;
      };
      input.in_mission = [&]() { return in_mission_state; };
      sdlfe::SdlZinHost zin_host(&input, client_width, client_height);

      int32_t cw = 0, ch = 0;
      zin_host.client_size(&cw, &ch);
      require(cw == client_width && ch == client_height,
              "Menu SdlZinHost changed original game client_size coordinates");

      // Central dialog_origin in canvas maps to top-left of centered 4:3 rect in window.
      int32_t sx = dialog_origin_x, sy = dialog_origin_y;
      zin_host.client_to_screen(&sx, &sy);
      require(sx == int32_t(std::lround(lc.expected_dialog_x)) &&
                  sy == int32_t(std::lround(lc.expected_dialog_y)),
              "Menu client_to_screen did not map dialog_origin to centered 4:3 origin");

      // Points across the entire native canvas (including wide 1147x480 corners that extend past
      // the 4:3 dialog and central dialog points) roundtrip through client_to_screen -> screen_to_client.
      for (int32_t cx :
           {0, dialog_origin_x, client_width / 2, dialog_origin_x + dialog_width - 1, client_width - 1}) {
        for (int32_t cy :
             {0, dialog_origin_y, client_height / 2, dialog_origin_y + dialog_height - 1, client_height - 1}) {
          int32_t wx = cx, wy = cy;
          zin_host.client_to_screen(&wx, &wy);
          if (cx >= dialog_origin_x && cx < dialog_origin_x + dialog_width &&
              cy >= dialog_origin_y && cy < dialog_origin_y + dialog_height) {
            require(wx >= int32_t(lc.expected_dialog_x) &&
                        wx <= int32_t(lc.expected_dialog_x + lc.expected_dialog_w) &&
                        wy >= int32_t(lc.expected_dialog_y) &&
                        wy <= int32_t(lc.expected_dialog_y + lc.expected_dialog_h),
                    "Central 640x480 dialog coordinate mapped outside centered 4:3 window area");
          }
          int32_t rx = wx, ry = wy;
          zin_host.screen_to_client(&rx, &ry);
          require(std::abs(rx - cx) <= 1 && std::abs(ry - cy) <= 1,
                  "Menu client_to_screen / screen_to_client roundtrip drifted by > 1 canvas pixel");
        }
      }

      // Relative mouse motion scale in menu matches uniform 1 / expected_scale (640 / expected_dialog_w).
      const float expected_mickey = float(dialog_width) / lc.expected_dialog_w;
      require(std::fabs(input.motion_scale() - expected_mickey) < 1e-5f,
              "Menu SdlInput::motion_scale did not use uniform 4:3 pixel scale");

      // Dynamic window resize updates menu input mapping immediately.
      cur_win_w = 1920;
      cur_win_h = 1080;
      int32_t resized_x = dialog_origin_x, resized_y = dialog_origin_y;
      zin_host.client_to_screen(&resized_x, &resized_y);
      require(resized_x == 240 && resized_y == 0,
              "Menu input transform did not track window resize to 1920x1080");

      // When menu_layout_active is false (env=0/unset/cpu/diagnostic), SdlInput and SdlZinHost
      // use the raw world shape without applying menu_frame_shape.
      cur_win_w = lc.win_w;
      cur_win_h = lc.win_h;
      shape.menu_layout_active = false;
      if (lc.frame_w == 3440 && lc.frame_h == 1440 && lc.win_w == 3440 && lc.win_h == 1440) {
        int32_t raw_x = dialog_origin_x, raw_y = dialog_origin_y;
        zin_host.client_to_screen(&raw_x, &raw_y);
        const int32_t expected_raw_x =
            lc.fit ? int32_t(std::lround(float(dialog_origin_x) * 3440.f / float(client_width)))
                   : dialog_origin_x * 3440 / client_width;
        require(raw_x == expected_raw_x &&
                    std::fabs(input.motion_scale() - float(client_width) / 3440.f) < 1e-5f,
                "Disabled menu_layout_active still applied 4:3 menu input transform");
      }

      // Switching to in-mission restores the full ultrawide frame even when menu_layout_active is true.
      shape.menu_layout_active = true;
      in_mission_state = true;
      if (lc.frame_w == 3440 && lc.frame_h == 1440 && lc.win_w == 3440 && lc.win_h == 1440 && lc.fit) {
        int32_t mx = 0, my = 0;
        zin_host.client_to_screen(&mx, &my);
        require(mx == 0 && my == 0 &&
                    std::fabs(input.motion_scale() - float(client_width) / 3440.f) < 1e-5f,
                "Menu 4:3 transform leaked into in-mission ultrawide input mapping");
      }
    }

    // 4b. Paired presentation & input agreement on unknown-write native CPU fallback (no HD background
    //     required) when MW3_MENU_GPU=1 vs MW3_MENU_GPU=0, plus destructor cleanup.
    {
      constexpr int canvas_w = 1147, canvas_h = 480, pitch_bytes = canvas_w * 2;
      std::vector<uint16_t> wide_frame(size_t(canvas_w) * canvas_h, uint16_t(0x07e0));
      sdlfe::FrameShape shared_shape;
      shared_shape.frame_w = 3440;
      shared_shape.frame_h = 1440;
      shared_shape.canvas_w = canvas_w;
      shared_shape.canvas_h = canvas_h;
      shared_shape.fit = true;

      sdlfe::SdlInput input;
      input.shape = &shared_shape;
      input.window_size = [](int* w, int* h) {
        *w = 3440;
        *h = 1440;
      };
      input.in_mission = []() { return false; };
      sdlfe::SdlZinHost zin_host(&input, canvas_w, canvas_h);

      sdlfe::HudOptions native_opts;
      native_opts.mode = "core-critical";
      native_opts.text = false;
      LiveMenuRecorder fallback_recorder;
      {
        sdlfe::SdlScreen2D screen(&fallback_recorder, native_opts, nullptr, &shared_shape);

        // With MW3_MENU_GPU=1, force an unknown-write native fallback on a 1147x480 menu canvas.
        // Screen presentation and SdlInput must both stay on the uniform menu transform.
        env_guard.set("1");
        screen.begin_menu_observation(wide_frame.data(), canvas_w, canvas_h, pitch_bytes);
        require(shared_shape.menu_layout_active,
                "begin_menu_observation did not activate shared menu_layout_active");
        zrndr::target2d() = {reinterpret_cast<uint8_t*>(wide_frame.data()), canvas_w, canvas_h,
                             pitch_bytes, 6};
        zrndr::observe_framebuffer_write(wide_frame.data(), "wide menu native fallback");
        screen.finish_menu_observation();
        screen.present_16(wide_frame.data(), canvas_w, canvas_h, pitch_bytes, true);
        require(fallback_recorder.draws.size() == 1 && shared_shape.menu_layout_active,
                "Unknown-write native fallback under MW3_MENU_GPU=1 lost shared menu_layout_active");
        const auto& fallback_quad = fallback_recorder.draws[0].vertices;
        const auto expected_fit =
            sdlfe::menu_fit_rect(float(canvas_w), float(canvas_h), shared_shape, canvas_w, canvas_h);
        require(std::fabs(fallback_quad[0].sx - expected_fit.x) < 1e-3f &&
                    std::fabs(fallback_quad[0].sy - expected_fit.y) < 1e-3f &&
                    std::fabs(fallback_quad[2].sx - (expected_fit.x + expected_fit.w)) < 1e-3f &&
                    std::fabs(fallback_quad[2].sy - (expected_fit.y + expected_fit.h)) < 1e-3f,
                "Native CPU fallback under MW3_MENU_GPU=1 did not draw into the uniform menu canvas rect");
        int32_t dialog_x = (canvas_w - 640) / 2, dialog_y = 0;
        zin_host.client_to_screen(&dialog_x, &dialog_y);
        require(dialog_x == 760 && dialog_y == 0,
                "Input mapping disagreed with uniform menu presentation after native CPU fallback");

        // With MW3_MENU_GPU=0, both presentation and input revert to the legacy world shape.
        env_guard.set("0");
        screen.begin_menu_observation(wide_frame.data(), canvas_w, canvas_h, pitch_bytes);
        require(!shared_shape.menu_layout_active,
                "MW3_MENU_GPU=0 did not clear shared menu_layout_active");
        screen.finish_menu_observation();
        screen.present_16(wide_frame.data(), canvas_w, canvas_h, pitch_bytes, true);
        require(fallback_recorder.draws.size() == 1 && !shared_shape.menu_layout_active,
                "MW3_MENU_GPU=0 native presentation kept menu_layout_active");
        const auto& legacy_quad = fallback_recorder.draws[0].vertices;
        require(legacy_quad[0].sx == 0.f && legacy_quad[0].sy == 0.f &&
                    legacy_quad[2].sx == float(canvas_w) && legacy_quad[2].sy == float(canvas_h),
                "MW3_MENU_GPU=0 native presentation changed legacy full-viewport quad");
        int32_t legacy_x = (canvas_w - 640) / 2, legacy_y = 0;
        zin_host.client_to_screen(&legacy_x, &legacy_y);
        require(legacy_x == int32_t(std::lround(float((canvas_w - 640) / 2) * 3440.f / float(canvas_w))),
                "MW3_MENU_GPU=0 input did not match legacy world-shape mapping");

        // During a mission the live GPU menu is on by default but must not apply: the engine
        // still arms menu recording at every flip, and a 2D-only frame presented then must use
        // the mission's frame shape, as SdlInput does.
        bool mission_running = false;
        input.in_mission = [&mission_running] { return mission_running; };
        screen.in_mission = [&mission_running] { return mission_running; };
        env_guard.set(nullptr);
        screen.begin_menu_observation(wide_frame.data(), canvas_w, canvas_h, pitch_bytes);
        screen.finish_menu_observation();
        screen.present_16(wide_frame.data(), canvas_w, canvas_h, pitch_bytes, true);
        require(shared_shape.menu_layout_active,
                "Menu before the mission did not use the default live menu layout");
        mission_running = true;
        screen.begin_menu_observation(wide_frame.data(), canvas_w, canvas_h, pitch_bytes);
        require(!zrndr::draw_observer() && !shared_shape.menu_layout_active,
                "Menu recording or the menu layout stayed armed during a mission");
        screen.finish_menu_observation();
        screen.present_16(wide_frame.data(), canvas_w, canvas_h, pitch_bytes, true);
        const auto& mission_quad = fallback_recorder.draws[0].vertices;
        require(fallback_recorder.draws.size() == 1 && !shared_shape.menu_layout_active &&
                    mission_quad[0].sx == 0.f && mission_quad[0].sy == 0.f &&
                    mission_quad[2].sx == float(canvas_w) && mission_quad[2].sy == float(canvas_h),
                "A 2D frame presented during a mission did not use the mission frame shape");
        int32_t mission_x = (canvas_w - 640) / 2, mission_y = 0;
        zin_host.client_to_screen(&mission_x, &mission_y);
        require(mission_x == legacy_x,
                "Input during a mission disagreed with the mission-shape presentation");
        mission_running = false;
        input.in_mission = []() { return false; };
        screen.in_mission = nullptr;

        // Re-activate before destruction to verify ~SdlScreen2D clears stale menu_layout_active.
        env_guard.set("1");
        screen.begin_menu_observation(wide_frame.data(), canvas_w, canvas_h, pitch_bytes);
        require(shared_shape.menu_layout_active, "Menu layout did not re-activate before destruction");
      }
      require(!shared_shape.menu_layout_active,
              "SdlScreen2D destructor left stale menu_layout_active on shared FrameShape");
      env_guard.set(nullptr);
    }
  }
}

// ---------------------------------------------------------------------------
// Issue 732 named HUD artwork: the 98-name catalogue, the pack lookup wiring,
// the host name-table lifetime and the shared decode budget. Synthetic MW3H
// files only; no game assets or fonts.

void write_mw3h(const std::filesystem::path& file, uint32_t width, uint32_t height, float u0,
                float v0, float u1, float v1, const std::vector<uint8_t>& rgba) {
  require(rgba.size() == size_t(width) * height * 4, "Synthetic MW3H pixel count mismatch");
  std::array<uint8_t, 28> header{};
  std::memcpy(header.data(), "MW3H", 4);
  std::memcpy(header.data() + 4, &width, 4);
  std::memcpy(header.data() + 8, &height, 4);
  std::memcpy(header.data() + 12, &u0, 4);
  std::memcpy(header.data() + 16, &v0, 4);
  std::memcpy(header.data() + 20, &u1, 4);
  std::memcpy(header.data() + 24, &v1, 4);
  std::ofstream out(file, std::ios::binary);
  out.write(reinterpret_cast<const char*>(header.data()), sizeof header);
  out.write(reinterpret_cast<const char*>(rgba.data()), rgba.size());
  require(bool(out), "Cannot write synthetic MW3H file");
}

std::string hex16(uint64_t value) {
  char buffer[17];
  std::snprintf(buffer, sizeof buffer, "%016llx", static_cast<unsigned long long>(value));
  return buffer;
}

// A 2x1 native source with no alpha plane, so blit16 reports it as one image.
struct NamedSource {
  std::array<uint16_t, 2> pixels{0xf800, 0x07e0};
  zimg::Texture tex{};
  NamedSource() {
    tex.width = tex.width_again = 2;
    tex.height = 1;
    tex.pixels = pixels.data();
    tex.flags = zimg::kTwoBytes;
  }
  uint64_t identity() const { return platform::hud_identity(2, 1, pixels.data(), pixels.size()); }
};

struct ScopedHost {
  ztwod::Host* saved;
  explicit ScopedHost(ztwod::Host* host) : saved(&ztwod::host()) { ztwod::set_host(host); }
  ~ScopedHost() { ztwod::set_host(saved); }
};

void startup_selection_checks(const std::filesystem::path& directory) {
  namespace fs = std::filesystem;
  std::vector<mech3::PackManifest> manifests(2);
  std::vector<mech3::HudInstalledPackRef> installed;
  for (size_t index = 0; index < manifests.size(); ++index) {
    auto& manifest = manifests[index];
    manifest.id = index == 0 ? "compass" : "heat";
    const std::string key = index == 0 ? "compass/frame" : "heat/meter";
    const auto folder = directory / manifest.id;
    fs::create_directories(folder);
    write_mw3h(folder / "image.rgba", 1, 1, 0, 0, 1, 1, {255, 0, 0, 255});
    const std::string registry =
        "{\"schema_version\":1,\"profile\":\"modular-hud-v1\",\"artwork\":[{\"name\":\"" +
        key + "\",\"image\":\"image.rgba\"}]}";
    std::ofstream(folder / "hud.json", std::ios::binary) << registry;
    manifest.file_bytes = {{"hud.json", registry.size()}, {"image.rgba", 32}};
    manifest.file_formats["image.rgba"] = "MW3H-v1";
    mech3::PackVisual visual;
    visual.kind = "ui";
    visual.target = "game:mw3";
    visual.files["registry"] = "hud.json";
    std::string why;
    require(zutl_json::parse("{\"hud_profile\":\"modular-hud-v1\"}", &visual.options, &why),
            "Cannot author startup fixture options");
    manifest.visuals.push_back(visual);
    mech3::HudInstalledPackRef ref;
    ref.folder = folder.generic_string();
    ref.installed_folder = manifest.id;
    ref.manifest = &manifest;
    installed.push_back(ref);
  }
  // A legacy sprite remains an identity lookup, carried after this pack's named records.
  const auto compass_folder = directory / "compass";
  write_mw3h(compass_folder / "legacy.rgba", 1, 1, 0, 0, 1, 1, {0, 255, 0, 255});
  const std::string legacy_registry =
      "{\"schema_version\":2,\"payload_profile\":\"prepared-ui-v1\",\"kind\":\"hud\","
      "\"sprites\":{\"0000000000000001\":\"legacy.rgba\"},\"background\":null}";
  std::ofstream(compass_folder / "legacy.json", std::ios::binary) << legacy_registry;
  manifests[0].file_bytes["legacy.json"] = legacy_registry.size();
  manifests[0].file_bytes["legacy.rgba"] = 32;
  manifests[0].file_formats["legacy.rgba"] = "MW3H-v1";
  mech3::PackVisual legacy;
  legacy.kind = "ui";
  legacy.target = "game:mw3";
  legacy.files["registry"] = "legacy.json";
  manifests[0].visuals.push_back(legacy);

  mech3::PackVisualsSelection selected;
  selected.present = true;
  selected.ids = {"heat", "compass"};
  const auto evaluate = [&](mech3::HudMode mode) {
    return mech3::evaluate_hud_packs(installed, selected, true, mode, "mw3", "single", {},
                                    mode == mech3::HudMode::core_critical,
                                    mode == mech3::HudMode::core_critical);
  };
  const auto startup = evaluate(mech3::HudMode::core_critical);
  auto selection = sdlfe::build_hud_artwork_selection(startup);
  require(selection.packs.size() == 2 && selection.packs[0].source == "heat" &&
              selection.packs[1].source == "compass",
          "SDL startup selection changed visuals.txt order");
  require(selection.packs[0].named.size() == 1 &&
              selection.packs[0].named[0].key == "heat/meter" &&
              fs::u8path(selection.packs[0].named[0].path).is_absolute(),
          "SDL startup selection lost the named image or its absolute open path");
  require(selection.packs[1].legacy.size() == 1 &&
              selection.packs[1].legacy[0].binding == 1 &&
              selection.packs[1].legacy[0].files.size() == 1 &&
              selection.packs[1].legacy[0].files[0].image_path == "legacy.rgba",
          "SDL startup selection lost the pending legacy binding");
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;
  Recorder recorder;
  sdlfe::GpuHud hud(recorder, options, selection);
  require(hud.decoded_bytes() == 12, "Deferred legacy file was not decoded with named images");
  selection.decoded_limit_bytes = 8;
  sdlfe::GpuHud limited(recorder, options, selection);
  require(limited.decoded_bytes() == 8, "Deferred legacy file exceeded the combined budget");
  require(sdlfe::build_hud_artwork_selection(evaluate(mech3::HudMode::original)).packs.empty(),
          "Original mode constructed a pack artwork selection");
  selected.present = false;
  require(sdlfe::build_hud_artwork_selection(evaluate(mech3::HudMode::core_critical)).packs.empty(),
          "Missing visuals.txt constructed a pack artwork selection");
}

void named_artwork_checks(const std::filesystem::path& directory) {
  std::filesystem::create_directories(directory);
  zrndr::set_menu_background_source(nullptr);
  constexpr int kW = 8, kH = 6, kPitch = 20;  // padded pitch: no full-unkeyed blit fast path
  const std::vector<uint8_t> kRed{255, 0, 0, 255}, kGreen{0, 255, 0, 255}, kBlue{0, 0, 255, 255},
      kWhite{255, 255, 255, 255}, kBlack{0, 0, 0, 255}, kYellow{255, 255, 0, 255};
  // Premultiplied (alpha 255) RGBA8 as the loader produces: R | G<<8 | B<<16 | A<<24.
  const uint32_t kPxRed = 0xff0000ffu, kPxGreen = 0xff00ff00u, kPxBlue = 0xffff0000u,
                 kPxWhite = 0xffffffffu, kPxBlack = 0xff000000u, kPxYellow = 0xff00ffffu;

  // Catalogue coverage: 98 public names, each mapped exactly once, native names
  // unique, the known archive-spelling quirks intact.
  {
    const auto& catalogue = mech3::hud_artwork_catalogue();
    const auto& native = mech3::hud_artwork_native_names();
    require(catalogue.size() == 98, "Named artwork catalogue size changed");
    require(native.size() == 98, "Native lookup name table size changed");
    std::set<std::string> keys(catalogue.begin(), catalogue.end());
    require(keys.size() == catalogue.size(), "Catalogue names are not unique");
    for (const auto& key : catalogue)
      require(native.count(key) == 1, "A catalogue key is not mapped exactly once");
    std::set<std::string> natives;
    for (const auto& [public_name, native_name] : native) {
      require(keys.count(public_name) == 1, "Native table names a key outside the catalogue");
      natives.insert(native_name);
    }
    require(natives.size() == native.size(), "Native lookup names are not unique");
    const std::map<std::string, std::string> expected_native_names{
        {"compass/tape", "hud_compass"},
        {"compass/frame", "hud_compass_frame"},
        {"speed/frame", "hud_speed_frame"},
        {"coolant/frame", "hud_coolant_frame"},
        {"jump-fuel/frame", "hud_fuel_frame"},
        {"heat/bar", "hud_heat_bar"},
        {"heat/meter", "hud_heat_meter"},
        {"heat/arrow", "lab_toggler_green"},
        {"reticle/on", "ret_on"},
        {"reticle/off", "ret_off"},
        {"reticle/over", "ret_over"},
        {"reticle/cant", "ret_cant"},
        {"zoom/off", "hud_zoomoff"},
        {"zoom/on", "hud_zoomon"},
        {"zoom/over", "hud_zoomover"},
        {"zoom/cant", "hud_zoomcant"},
        {"status/light/green", "hud_light_green"},
        {"status/light/yellow", "hud_light_yellow"},
        {"status/light/red", "hud_light_red"},
        {"weapons/select", "hud_weapon_select"},
        {"weapons/chain", "hud_weapon_chain"},
        {"damage/background/blue", "dmg_bg_blue"},
        {"damage/background/red", "dmg_bg_red"},
        {"damage/background/green", "dmg_bg_grn"},
        {"damage/head/blue", "dmg_head_blue"},
        {"damage/head/green", "dmg_head_grn"},
        {"damage/head/yellow", "dmg_head_yel"},
        {"damage/head/red", "dmg_head_red"},
        {"damage/head/black", "dmg_head_blk"},
        {"damage/ltorso/blue", "dmg_ltorso_blue"},
        {"damage/ltorso/green", "dmg_ltorso_grn"},
        {"damage/ltorso/yellow", "dmg_ltorso_yel"},
        {"damage/ltorso/red", "dmg_ltorso_red"},
        {"damage/ltorso/black", "dmg_ltorso_blk"},
        {"damage/rtorso/blue", "dmg_rtorso_blue"},
        {"damage/rtorso/green", "dmg_rtorso_grn"},
        {"damage/rtorso/yellow", "dmg_rtorso_yel"},
        {"damage/rtorso/red", "dmg_rtorso_red"},
        {"damage/rtorso/black", "dmg_rtorso_blk"},
        {"damage/ctorso/blue", "dmg_ctorso_blue"},
        {"damage/ctorso/green", "dmg_ctorso_grn"},
        {"damage/ctorso/yellow", "dmg_ctorso_yel"},
        {"damage/ctorso/red", "dmg_ctorso_red"},
        {"damage/ctorso/black", "dmg_ctorso_blk"},
        {"damage/larm/blue", "dmg_larm_blue"},
        {"damage/larm/green", "dmg_larm_grn"},
        {"damage/larm/yellow", "dmg_larm_yel"},
        {"damage/larm/red", "dmg_larm_red"},
        {"damage/larm/black", "dmg_larm_blk"},
        {"damage/rarm/blue", "dmg_rarm_blue"},
        {"damage/rarm/green", "dmg_rarm_grn"},
        {"damage/rarm/yellow", "dmg_rarm_yel"},
        {"damage/rarm/red", "dmg_rarm_red"},
        {"damage/rarm/black", "dmg_rarm_blk"},
        {"damage/lleg/blue", "dmg_lleg_blue"},
        {"damage/lleg/green", "dmg_lleg_grn"},
        {"damage/lleg/yellow", "dmg_lleg_yel"},
        {"damage/lleg/red", "dmg_lleg_red"},
        {"damage/lleg/black", "dmg_lleg_blk"},
        {"damage/rleg/blue", "dmg_rleg_blue"},
        {"damage/rleg/green", "dmg_rleg_grn"},
        {"damage/rleg/yellow", "dmg_rleg_yel"},
        {"damage/rleg/red", "dmg_rleg_red"},
        {"damage/rleg/black", "dmg_rleg_blk"},
        {"target/arrow/ally/left", "hud_allyarrow_left"},
        {"target/arrow/ally/right", "hud_allyarrow_right"},
        {"target/arrow/ally/up", "hud_allyarrow_up"},
        {"target/arrow/ally/down", "hud_allyarrow_down"},
        {"target/arrow/enemy/left", "hud_enarrow_left"},
        {"target/arrow/enemy/right", "hud_enarrow_right"},
        {"target/arrow/enemy/up", "hud_enarrow_up"},
        {"target/arrow/enemy/down", "hud_enarrow_down"},
        {"target/arrow/other/left", "hud_othererrow_left"},
        {"target/arrow/other/right", "hud_othererrow_right"},
        {"target/arrow/other/up", "hud_othererrow_up"},
        {"target/arrow/other/down", "hud_othererrow_down"},
        {"radar/blip/mech/ally", "hud_mech_ally_sm"},
        {"radar/blip/mech/enemy", "hud_mech_enemy_sm"},
        {"radar/blip/mech/other", "hud_mech_other_sm"},
        {"radar/blip/vehicle/ally", "hud_veh_ally_sm"},
        {"radar/blip/vehicle/enemy", "hud_veh_enemy_sm"},
        {"radar/blip/vehicle/other", "hud_veh_other_sm"},
        {"radar/blip/turret/ally", "hud_turret_ally_sm"},
        {"radar/blip/turret/enemy", "hud_turret_enemy_sm"},
        {"radar/blip/turret/other", "hud_turret_other_sm"},
        {"radar/blip/target/ally", "hud_target_ally_sm"},
        {"radar/blip/target/enemy", "hud_target_enemy_sm"},
        {"radar/blip/target/other", "hud_target_other_sm"},
        {"waypoint/icon", "hud_waypoint_icon"},
        {"waypoint/dock-icon", "hud_mfbwaypoint_icon"},
        {"waypoint/arrow/left", "hud_navarrow_left"},
        {"waypoint/arrow/right", "hud_navarrow_right"},
        {"waypoint/arrow/up", "hud_navarrow_up"},
        {"waypoint/arrow/down", "hud_navarrow_down"},
        {"waypoint/dock-arrow/left", "hud_mfbarrow_left"},
        {"waypoint/dock-arrow/right", "hud_mfbarrow_right"},
        {"waypoint/dock-arrow/up", "hud_mfbarrow_up"},
        {"waypoint/dock-arrow/down", "hud_mfbarrow_down"},
    };
    require(native == expected_native_names, "Native lookup pairs differ from contract 4");
  }

  sdlfe::SdlTwodHost host(nullptr, nullptr, nullptr);
  ScopedHost host_guard(&host);
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;

  const auto pack_dir = directory / "packA";
  std::filesystem::create_directories(pack_dir);
  // Padded replacement for reticle/on: 4x2 with the UV rectangle 0.25..0.75 x 0..1.
  write_mw3h(pack_dir / "ret_on.rgba", 4, 2, 0.25f, 0.f, 0.75f, 1.f,
             {kRed[0], kRed[1], kRed[2], kRed[3], kGreen[0], kGreen[1], kGreen[2], kGreen[3],
              kRed[0], kRed[1], kRed[2], kRed[3], kGreen[0], kGreen[1], kGreen[2], kGreen[3],
              kBlue[0], kBlue[1], kBlue[2], kBlue[3], kYellow[0], kYellow[1], kYellow[2],
              kYellow[3], kBlue[0], kBlue[1], kBlue[2], kBlue[3], kYellow[0], kYellow[1],
              kYellow[2], kYellow[3]});
  const std::vector<uint32_t> kRetOn = {kPxRed, kPxGreen, kPxRed, kPxGreen,
                                        kPxBlue, kPxYellow, kPxBlue, kPxYellow};

  auto add_named = [](sdlfe::HudSelectedPackInput& pack, const char* key, const std::string& path,
                      size_t binding, bool valid) {
    sdlfe::HudNamedCandidate candidate;
    candidate.key = key;
    candidate.path = path;
    candidate.image_path = std::filesystem::path(path).filename().generic_string();
    candidate.binding = binding;
    candidate.valid = valid;
    pack.named.push_back(std::move(candidate));
  };
  auto legacy_image = [](uint32_t a, uint32_t b) {
    auto image = std::make_shared<platform::HudImage>();
    image->width = 2;
    image->height = 1;
    image->u0 = 0;
    image->v0 = 0;
    image->u1 = 1;
    image->v1 = 1;
    image->pixels = {a, b};  // already-decoded values are premultiplied (caller contract)
    return image;
  };

  std::vector<uint16_t> shadow(size_t(kPitch / 2) * kH, 0x1234);
  auto begin_mission = [&](sdlfe::GpuHud& hud) {
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), uint32_t(kW), uint32_t(kH),
                         uint32_t(kPitch), 6};
    hud.begin(shadow.data(), kW, kH, kPitch, kH);
  };
  auto drawn_pixels = [&](const Recorder& recorder, size_t draw_index) {
    const int handle = recorder.draws.at(draw_index).state.texture;
    require(handle >= 0, "Named artwork draw had no texture");
    return recorder.image_records.at(size_t(handle)).pixels;
  };

  // --- Name replacement: padded UVs, crop, changed pixels, twice in one frame,
  //     the name from the host side table (not from pixels).
  {
    sdlfe::HudArtworkSelection selection;
    sdlfe::HudSelectedPackInput pack;
    pack.source = "packA";
    add_named(pack, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
    selection.packs.push_back(pack);

    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 32, "Named record was not charged once (4x2x4 bytes)");

    NamedSource src;
    host.remember_image_name(&src.tex, "ret_on");
    require(host.image_name(&src.tex) && *host.image_name(&src.tex) == "ret_on",
            "Host side table did not record the image name");

    begin_mission(hud);
    zrndr::blit16(&src.tex, 1, 2, 0, nullptr);
    src.pixels[0] = 0x001f;  // changed base pixels must not break the name lookup
    zrndr::blit16(&src.tex, 4, 2, 0, nullptr);
    require(hud.finish(), "Named artwork mission frame fell back");
    require(recorder.draws.size() == 2, "Named artwork drew the wrong quad count");
    require(recorder.draws[0].state.texture == recorder.draws[1].state.texture,
            "Repeated draws of one named source did not share the replacement texture");
    require(drawn_pixels(recorder, 0) == kRetOn,
            "Named replacement pixels were not uploaded from the pack file");
    const auto& v = recorder.draws[0].vertices;
    require(v[0].sx == 1.f && v[0].sy == 2.f && v[2].sx == 3.f && v[2].sy == 3.f,
            "Named replacement changed the logical quad position/size");
    require(v[0].tu == 0.25f && v[0].tv == 0.f && v[2].tu == 0.75f && v[2].tv == 1.f,
            "Named replacement lost the padded UV rectangle");

    begin_mission(hud);
    const zrndr::BlitRect crop{1, 0, 2, 1};
    zrndr::blit16(&src.tex, 0, 0, 0, &crop);
    require(hud.finish(), "Cropped named artwork frame fell back");
    const auto& cv = recorder.draws.back().vertices;
    require(cv[0].sx == 0.f && cv[0].sy == 0.f && cv[2].sx == 1.f && cv[2].sy == 1.f,
            "Cropped named replacement changed the logical quad");
    require(cv[0].tu == 0.5f && cv[2].tu == 0.75f && cv[0].tv == 0.f && cv[2].tv == 1.f,
            "Cropped named replacement lost the crop's UV window");
    host.forget_image_name(&src.tex);  // the stack source goes away; clear its name
  }

  // --- Lifetime: made() clears a stale name; every free path clears the record.
  {
    NamedSource src;
    host.remember_image_name(&src.tex, "ret_on");
    require(host.image_name(&src.tex) != nullptr, "remember_image_name did not record");
    host.made(&src.tex);
    require(host.image_name(&src.tex) == nullptr,
            "made() did not clear a stale name at a reused address");
    host.remember_image_name(&src.tex, "hud_compass");
    require(host.image_name(&src.tex) && *host.image_name(&src.tex) == "hud_compass",
            "A deterministic reused address did not acquire its different lookup name");
    host.forget_image_name(&src.tex);

    auto* grabbed = host.image_new(2, 1);
    host.remember_image_name(grabbed, "ret_on");
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), uint32_t(kW), uint32_t(kH),
                         uint32_t(kPitch), 6};
    ztwod::Rect grab_rect{0, 0, 2, 1};
    require(host.screen_grab_rect(0, &grab_rect, grabbed) == grabbed,
            "screen_grab_rect did not reuse the supplied named image");
    require(host.image_name(grabbed) == nullptr,
            "screen_grab_rect into a named image did not clear its name");
    host.free_image(grabbed);

    zimg::Texture* made_tex = host.image_new(2, 2);
    require(made_tex && host.image_name(made_tex) == nullptr, "image_new acquired a stale name");
    host.remember_image_name(made_tex, "ret_on");
    host.free_image(made_tex);
    require(host.image_name(made_tex) == nullptr, "free_image did not clear the name record");

    zimg::Texture* freed_direct = host.image_new(2, 2);
    host.remember_image_name(freed_direct, "ret_on");
    host.texture_free(freed_direct);
    require(host.image_name(freed_direct) == nullptr, "texture_free did not clear the name record");

    zimg::Texture* raw_freed = host.image_new(1, 1);
    host.remember_image_name(raw_freed, "ret_on");
    zimg::free_texture(raw_freed);
    require(host.image_name(raw_freed) == nullptr,
            "raw zimg::free_texture did not clear the name record");
    // All of the above are metadata queries only; no freed pointer is dereferenced.
  }

  // The owner of a name table must clear it even when another host is active.
  {
    ztwod::Host inactive_host;
    zimg::Texture* texture = host.image_new(1, 1);
    inactive_host.remember_image_name(texture, "ret_on");
    inactive_host.texture_free(texture);
    require(inactive_host.image_name(texture) == nullptr,
            "Base texture_free left a name in the non-active owning host");
    texture = host.image_new(1, 1);
    inactive_host.remember_image_name(texture, "ret_on");
    host.remember_image_name(texture, "hud_compass");
    ztwod::Host copied_host(inactive_host);
    zimg::free_texture(texture);
    require(inactive_host.image_name(texture) == nullptr &&
                copied_host.image_name(texture) == nullptr && host.image_name(texture) == nullptr,
            "Raw free left a name in a live inactive or copied host");
  }

  // --- An authored tiny zbd (no game assets): image_get remembers, the cached
  //     get keeps the name, refcounted release clears only the last free, and a
  //     direct texture_free drops the cache entry so a later get cannot alias.
  {
    const auto zbd_dir = directory / "zbd";
    std::filesystem::create_directories(zbd_dir);
    constexpr uint32_t texture_count = 2;
    std::vector<uint8_t> zbd(0x18 + texture_count * 0x28, 0);
    const uint32_t has_entries = 1;
    std::memcpy(zbd.data() + 4, &has_entries, 4);
    std::memcpy(zbd.data() + 12, &texture_count, 4);
    for (uint32_t index = 0; index < texture_count; ++index) {
      const char* entry_name = index == 0 ? "ret_on" : "hud_compass";
      const size_t entry = 0x18 + index * 0x28;
      std::memcpy(zbd.data() + entry, entry_name, std::strlen(entry_name));
      const uint32_t offset = uint32_t(zbd.size()), no_palette = 0xffffffffu;
      std::memcpy(zbd.data() + entry + 32, &offset, 4);
      std::memcpy(zbd.data() + entry + 36, &no_palette, 4);
      const uint16_t w = 2, h = 1;
      const uint16_t pixels[2] = {0xf800, 0x07e0};
      zbd.resize(offset + 16 + sizeof pixels, 0);
      zbd[offset] = zimg::kTwoBytes;
      std::memcpy(zbd.data() + offset + 4, &w, 2);
      std::memcpy(zbd.data() + offset + 6, &h, 2);
      std::memcpy(zbd.data() + offset + 16, pixels, sizeof pixels);
    }
    {
      std::ofstream out(zbd_dir / "rtestimg.zbd", std::ios::binary);
      out.write(reinterpret_cast<const char*>(zbd.data()), zbd.size());
      require(bool(out), "Cannot write synthetic zbd");
    }
    const std::string dir_string = zbd_dir.string() + "/";
    const char* saved_dir = zimg::state().dir;
    zimg::state().dir = dir_string.c_str();
    zimg::new_library("testimg", 0, true);
    zimg::open_all(0);

    zimg::Texture* first = host.image_get("ret_on");
    require(first != nullptr, "image_get did not load the authored zbd texture");
    require(host.image_name(first) && *host.image_name(first) == "ret_on",
            "First image_get did not remember the lookup name");
    zimg::Texture* second = host.image_get("ret_on");
    require(second == first, "Cached image_get reloaded the texture");
    require(host.image_name(second) && *host.image_name(second) == "ret_on",
            "Cached image_get lost the name");
    host.image_release(second);  // refs 2 -> 1: the name stays while refs remain
    require(host.image_name(first) && *host.image_name(first) == "ret_on",
            "image_release cleared the name while references remain");
    const zimg::Texture* last = first;
    host.image_release(first);  // refs 0: freed, name cleared
    require(host.image_name(last) == nullptr, "Last image_release did not clear the name");

    // The allocator may reuse the released address; neither outcome may retain
    // ret_on. made() above also tests reuse at one guaranteed identical address.
    zimg::Texture* different = host.image_get("hud_compass");
    const bool different_name_correct = different && host.image_name(different) &&
                                        *host.image_name(different) == "hud_compass";
    host.image_release(different);

    zimg::Texture* reloaded = host.image_get("ret_on");
    require(reloaded != nullptr && host.image_name(reloaded) &&
                *host.image_name(reloaded) == "ret_on",
            "image_get after the last release did not reload and remember");
    host.texture_free(reloaded);  // direct free: the cache entry and the name must go
    require(host.image_name(reloaded) == nullptr, "texture_free did not clear a cached name");
    zimg::Texture* after_free = host.image_get("ret_on");
    require(after_free != nullptr && after_free->pixels != nullptr,
            "image_get after a direct texture_free returned no live texture");
    require(host.image_name(after_free) && *host.image_name(after_free) == "ret_on",
            "image_get after a direct texture_free aliased the freed cache entry");
    host.image_release(after_free);

    zimg::free_all(0);
    zimg::state().dir = saved_dir;
    // Close the archive before this intentional-failure regression can throw;
    // Windows cannot remove an open fixture during the outer failure cleanup.
    require(different_name_correct,
            "A different name loaded after release retained the prior name");
  }

  // --- Retagging: a different known name uses its key; no name uses native.
  {
    write_mw3h(pack_dir / "compass.rgba", 2, 2, 0.f, 0.f, 1.f, 1.f,
               {kBlue[0], kBlue[1], kBlue[2], kBlue[3], kBlue[0], kBlue[1], kBlue[2], kBlue[3],
                kYellow[0], kYellow[1], kYellow[2], kYellow[3], kYellow[0], kYellow[1],
                kYellow[2], kYellow[3]});
    sdlfe::HudArtworkSelection selection;
    sdlfe::HudSelectedPackInput pack;
    pack.source = "packA";
    add_named(pack, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
    add_named(pack, "compass/tape", (pack_dir / "compass.rgba").string(), 1, true);
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);

    NamedSource src;
    host.remember_image_name(&src.tex, "hud_compass");  // maps to compass/tape
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish(), "Retagged named artwork frame fell back");
    require(drawn_pixels(recorder, 0) ==
                std::vector<uint32_t>({kPxBlue, kPxBlue, kPxYellow, kPxYellow}),
            "Draw did not use the retagged name's key (compass/tape)");

    host.forget_image_name(&src.tex);  // no name: native pixels, no replacement
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish(), "Unnamed source frame fell back");
    require(drawn_pixels(recorder, recorder.draws.size() - 1) ==
                std::vector<uint32_t>({kPxRed, kPxGreen}),
            "Unnamed source did not draw the native image");
  }

  // --- Pack order: first of two packs wins; an invalid first falls through; a
  //     corrupt/truncated first falls through to the second.
  {
    const auto dir_b = directory / "packB";
    std::filesystem::create_directories(dir_b);
    write_mw3h(dir_b / "ret_on.rgba", 2, 2, 0.f, 0.f, 1.f, 1.f,
               {kBlue[0], kBlue[1], kBlue[2], kBlue[3], kBlue[0], kBlue[1], kBlue[2], kBlue[3],
                kBlue[0], kBlue[1], kBlue[2], kBlue[3], kBlue[0], kBlue[1], kBlue[2], kBlue[3]});
    const std::vector<uint32_t> kPackB = {kPxBlue, kPxBlue, kPxBlue, kPxBlue};
    // A truncated file: valid 28-byte header, pixel payload missing.
    {
      std::array<uint8_t, 28> header{};
      std::memcpy(header.data(), "MW3H", 4);
      const uint32_t w = 2, h = 2;
      std::memcpy(header.data() + 4, &w, 4);
      std::memcpy(header.data() + 8, &h, 4);
      const float uv[4] = {0.f, 0.f, 1.f, 1.f};
      std::memcpy(header.data() + 12, uv, sizeof uv);
      std::ofstream out(dir_b / "corrupt.rgba", std::ios::binary);
      out.write(reinterpret_cast<const char*>(header.data()), sizeof header);
      out.write("xx", 2);  // far short of 16 pixel bytes
      require(bool(out), "Cannot write truncated MW3H file");
    }

    auto named_pixels = [&](sdlfe::HudArtworkSelection& selection, const char* tag) {
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options, selection);
      NamedSource src;
      host.remember_image_name(&src.tex, tag);
      begin_mission(hud);
      zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
      require(hud.finish(), "Pack-order frame fell back");
      const auto pixels = drawn_pixels(recorder, 0);
      host.forget_image_name(&src.tex);
      return pixels;
    };

    {
      sdlfe::HudArtworkSelection selection;
      sdlfe::HudSelectedPackInput pack_a;
      pack_a.source = "packA";
      add_named(pack_a, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
      sdlfe::HudSelectedPackInput pack_b;
      pack_b.source = "packB";
      add_named(pack_b, "reticle/on", (dir_b / "ret_on.rgba").string(), 0, true);
      selection.packs = {pack_a, pack_b};
      require(named_pixels(selection, "ret_on") == kRetOn,
              "The first of two packs did not win the named key");
    }
    {
      sdlfe::HudArtworkSelection selection;
      sdlfe::HudSelectedPackInput invalid_first;
      invalid_first.source = "packInvalid";
      add_named(invalid_first, "reticle/on", (dir_b / "ret_on.rgba").string(), 0, false);
      sdlfe::HudSelectedPackInput valid_second;
      valid_second.source = "packB";
      add_named(valid_second, "reticle/on", (dir_b / "ret_on.rgba").string(), 0, true);
      selection.packs = {invalid_first, valid_second};
      require(named_pixels(selection, "ret_on") == kPackB,
              "An invalid first candidate did not fall through to the second pack");
    }
    {
      sdlfe::HudArtworkSelection selection;
      sdlfe::HudSelectedPackInput corrupt_first;
      corrupt_first.source = "packCorrupt";
      add_named(corrupt_first, "reticle/on", (dir_b / "corrupt.rgba").string(), 0, true);
      sdlfe::HudSelectedPackInput valid_second;
      valid_second.source = "packB";
      add_named(valid_second, "reticle/on", (dir_b / "ret_on.rgba").string(), 0, true);
      selection.packs = {corrupt_first, valid_second};
      require(named_pixels(selection, "ret_on") == kPackB,
              "A corrupt first candidate did not fall through to the second pack");
    }
  }

  // --- Two distinct keys sharing one path decode once (and charge once).
  {
    const auto shared = pack_dir / "shared.rgba";
    write_mw3h(shared, 1, 2, 0.f, 0.f, 1.f, 1.f,
               {kRed[0], kRed[1], kRed[2], kRed[3], kGreen[0], kGreen[1], kGreen[2], kGreen[3]});
    const std::vector<uint32_t> kShared = {kPxRed, kPxGreen};
    sdlfe::HudArtworkSelection selection;
    sdlfe::HudSelectedPackInput pack;
    pack.source = "packA";
    add_named(pack, "reticle/on", shared.string(), 0, true);
    add_named(pack, "reticle/off", shared.string(), 1, true);
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 8, "Two keys sharing one path were charged twice");
    // Overwrite the payload after construction: a second decode would show it.
    write_mw3h(shared, 1, 2, 0.f, 0.f, 1.f, 1.f,
               {kBlue[0], kBlue[1], kBlue[2], kBlue[3], kBlue[0], kBlue[1], kBlue[2], kBlue[3]});
    NamedSource on, off;
    host.remember_image_name(&on.tex, "ret_on");
    host.remember_image_name(&off.tex, "ret_off");
    begin_mission(hud);
    zrndr::blit16(&on.tex, 0, 0, 0, nullptr);
    zrndr::blit16(&off.tex, 3, 0, 0, nullptr);
    require(hud.finish(), "Shared-path frame fell back");
    require(drawn_pixels(recorder, 0) == kShared && drawn_pixels(recorder, 1) == kShared,
            "A shared path was decoded twice (payload changed after construction)");
    host.forget_image_name(&on.tex);
    host.forget_image_name(&off.tex);
  }

  // --- Standalone root hash match beats every pack; earlier pack legacy beats
  //     later named; same-pack named over legacy records hud-redundant once;
  //     unknown native name still matches legacy by hash; unmatched unnamed
  //     source draws native.
  {
    NamedSource src;
    const uint64_t identity = src.identity();
    const auto standalone_dir = directory / "standalone";
    std::filesystem::create_directories(standalone_dir);
    write_mw3h(standalone_dir / (hex16(identity) + ".rgba"), 2, 1, 0.f, 0.f, 1.f, 1.f,
               {kWhite[0], kWhite[1], kWhite[2], kWhite[3], kBlack[0], kBlack[1], kBlack[2],
                kBlack[3]});
    const std::vector<uint32_t> kStandalone = {kPxWhite, kPxBlack};
    const std::vector<uint32_t> kLegacy = {kPxGreen, kPxBlue};

    sdlfe::HudOptions standalone_options = options;
    standalone_options.artwork = {standalone_dir.string()};
    sdlfe::HudArtworkSelection selection;
    sdlfe::HudSelectedPackInput pack;
    pack.source = "packA";
    add_named(pack, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, standalone_options, selection);
    host.remember_image_name(&src.tex, "ret_on");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish(), "Standalone-vs-pack frame fell back");
    require(drawn_pixels(recorder, 0) == kStandalone,
            "A standalone root hash match did not beat every pack");

    // Earlier pack legacy beats a later pack's named record.
    sdlfe::HudArtworkSelection legacy_first;
    sdlfe::HudSelectedPackInput pack1;
    pack1.source = "pack1";
    sdlfe::HudLegacyBindingInput legacy1;
    legacy1.binding = 3;
    legacy1.artwork.emplace(identity, legacy_image(kLegacy[0], kLegacy[1]));
    legacy1.image_paths.emplace(identity, "legacy/a.rgba");
    pack1.legacy.push_back(legacy1);
    sdlfe::HudSelectedPackInput pack2;
    pack2.source = "pack2";
    add_named(pack2, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
    legacy_first.packs = {pack1, pack2};
    {
      Recorder recorder2;
      sdlfe::GpuHud hud2(recorder2, options, legacy_first);
      begin_mission(hud2);
      zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
      require(hud2.finish(), "Legacy-vs-named frame fell back");
      require(drawn_pixels(recorder2, 0) == kLegacy,
              "An earlier pack's legacy match did not beat a later pack's named record");
      require(hud2.redundant_named_wins().empty(),
              "Cross-pack legacy/named produced same-pack redundant evidence");
    }

    // Same pack: named over legacy records the redundant win once, even after
    // repeated use; an unknown native name still matches legacy by hash.
    sdlfe::HudArtworkSelection same_pack;
    sdlfe::HudSelectedPackInput pack3;
    pack3.source = "packSame";
    add_named(pack3, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
    sdlfe::HudLegacyBindingInput legacy3;
    legacy3.binding = 5;
    legacy3.artwork.emplace(identity, legacy_image(kLegacy[0], kLegacy[1]));
    legacy3.image_paths.emplace(identity, "legacy/b.rgba");
    pack3.legacy.push_back(legacy3);
    same_pack.packs.push_back(pack3);
    Recorder recorder3;
    sdlfe::GpuHud hud3(recorder3, options, same_pack);
    begin_mission(hud3);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    zrndr::blit16(&src.tex, 2, 2, 0, nullptr);
    require(hud3.finish(), "Same-pack named/legacy frame fell back");
    require(drawn_pixels(recorder3, 0) == kRetOn,
            "Same-pack named record did not win over the matching legacy record");
    const auto& wins = hud3.redundant_named_wins();
    require(wins.size() == 1 && wins[0].key == "reticle/on" && wins[0].source == "packSame" &&
                wins[0].binding == 0 && wins[0].legacy_binding == 5,
            "hud-redundant evidence missing, wrong, or duplicated after repeated use");

    host.remember_image_name(&src.tex, "not_a_catalogue_name");
    begin_mission(hud3);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud3.finish(), "Unknown-name legacy frame fell back");
    require(drawn_pixels(recorder3, recorder3.draws.size() - 1) == kLegacy,
            "An unknown native name did not match the legacy record by hash");
    host.forget_image_name(&src.tex);

    NamedSource other;
    other.pixels = {0x1234, 0x5678};
    begin_mission(hud3);
    zrndr::blit16(&other.tex, 0, 0, 0, nullptr);
    require(hud3.finish(), "Unmatched unnamed frame fell back");
    require(drawn_pixels(recorder3, recorder3.draws.size() - 1) ==
                std::vector<uint32_t>({expand_565(0x1234), expand_565(0x5678)}),
            "An unmatched unnamed source did not draw native (hash match unchanged)");
  }

  // --- Menu frames ignore pack replacements; a null native blit emits nothing
  //     even when the selected key has a valid named record.
  {
    sdlfe::HudArtworkSelection selection;
    sdlfe::HudSelectedPackInput pack;
    pack.source = "packA";
    add_named(pack, "reticle/on", (pack_dir / "ret_on.rgba").string(), 0, true);
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    NamedSource src;
    host.remember_image_name(&src.tex, "ret_on");

    zrndr::target2d() = {reinterpret_cast<uint8_t*>(shadow.data()), uint32_t(kW), uint32_t(kH),
                         uint32_t(kPitch), 6};
    require(hud.begin_menu(shadow.data(), kW, kH, kPitch, kH), "Menu begin failed");
    zrndr::blit16(&src.tex, 1, 1, 0, nullptr);
    require(hud.finish(), "Menu frame with a selected named key fell back");
    require(drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxRed, kPxGreen}),
            "A menu frame applied a pack replacement");

    begin_mission(hud);
    ztwod::host().blit(nullptr, 0, 0, 0, nullptr);
    require(!hud.finish() && hud.frame_stats().images == 0 && recorder.draws.size() == 1,
            "host.blit(nullptr) emitted an image for a selected named key");
    host.forget_image_name(&src.tex);
  }

  // --- Original mode rejects before reading any invalid standalone/named path.
  {
    sdlfe::HudOptions bad_options;
    bad_options.mode = "original";
    bad_options.artwork = {(directory / "missing-root").string()};
    sdlfe::HudArtworkSelection bad_selection;
    sdlfe::HudSelectedPackInput bad_pack;
    bad_pack.source = "packBad";
    add_named(bad_pack, "reticle/on", (directory / "missing.rgba").string(), 0, true);
    bad_selection.packs.push_back(bad_pack);
    Recorder recorder;
    bool rejected = false;
    try {
      sdlfe::GpuHud hud(recorder, bad_options, bad_selection);
    } catch (const std::runtime_error& error) {
      rejected = true;
      require(std::string(error.what()) == "GPU HUD requires core-critical mode",
              "Original mode rejection message changed");
    }
    require(rejected, "Original mode with invalid artwork/selection inputs was accepted");
    require(recorder.images.empty(), "Original mode rejection uploaded textures");
  }

  // Decoded legacy values obey the same MW3H dimensions as file-loaded values.
  for (bool too_wide : {true, false}) {
    NamedSource src;
    host.made(&src.tex);
    auto image = std::make_shared<platform::HudImage>();
    image->width = too_wide ? 8193 : 1;
    image->height = too_wide ? 1 : 8193;
    image->pixels.assign(8193, kPxRed);
    sdlfe::HudLegacyBindingInput binding;
    binding.artwork.emplace(src.identity(), image);
    binding.image_paths.emplace(src.identity(), "oversized.rgba");
    sdlfe::HudSelectedPackInput pack;
    pack.source = "oversized-legacy";
    pack.legacy.push_back(binding);
    sdlfe::HudArtworkSelection selection;
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 0, "An oversized decoded legacy image was admitted");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() && drawn_pixels(recorder, 0).size() == 2,
            "An invalid legacy value did not fall through to native artwork");
  }

  // --- A candidate key outside the catalogue is never decoded.
  {
    sdlfe::HudArtworkSelection selection;
    sdlfe::HudSelectedPackInput pack;
    pack.source = "packA";
    add_named(pack, "not/in/catalogue", (pack_dir / "ret_on.rgba").string(), 0, true);
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 0, "A key outside the catalogue was decoded");
  }

  // An earlier installed entry can charge a path before a later named decode.
  // The installed folder is an opening location, never part of charge identity.
  {
    const auto other_folder = directory / "other-install";
    std::filesystem::create_directories(other_folder);
    write_mw3h(other_folder / "shared.rgba", 2, 1, 0, 0, 1, 1,
               {0, 0, 255, 255, 255, 255, 0, 255});
    NamedSource src;
    sdlfe::HudLegacyBindingInput legacy;
    legacy.artwork.emplace(src.identity() + 1, legacy_image(kPxBlue, kPxYellow));
    legacy.image_paths.emplace(src.identity() + 1, "ui/shared.rgba");
    sdlfe::HudSelectedPackInput earlier, later;
    earlier.source = later.source = "shared-pack";
    earlier.legacy.push_back(legacy);
    add_named(later, "reticle/on", (other_folder / "shared.rgba").string(), 0, true);
    later.named.back().image_path = "ui/shared.rgba";
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = 8;
    selection.packs = {earlier, later};
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 8, "Earlier legacy and later named path charged twice");
    host.remember_image_name(&src.tex, "ret_on");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() &&
                drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxBlue, kPxYellow}),
            "An already charged legacy path did not decode as a later named record");
    host.forget_image_name(&src.tex);
  }

  // Two installed entries share a pack id and relative path but open different
  // files. The decode cache must not reuse the first file's result (a failure
  // or other pixels) for the second; the charge is still shared.
  for (bool first_missing : {true, false}) {
    const auto folder_a = directory / "install-a";
    const auto folder_b = directory / "install-b";
    std::filesystem::create_directories(folder_a);
    std::filesystem::create_directories(folder_b);
    std::filesystem::remove(folder_a / "shared.rgba");
    if (!first_missing)
      write_mw3h(folder_a / "shared.rgba", 2, 1, 0, 0, 1, 1, {255, 0, 0, 255, 255, 0, 0, 255});
    write_mw3h(folder_b / "shared.rgba", 2, 1, 0, 0, 1, 1, {0, 0, 255, 255, 0, 0, 255, 255});
    sdlfe::HudSelectedPackInput first, second;
    first.source = second.source = "same-id";
    add_named(first, "compass/tape", (folder_a / "shared.rgba").string(), 0, true);
    first.named.back().image_path = "ui/shared.rgba";
    add_named(second, "reticle/on", (folder_b / "shared.rgba").string(), 0, true);
    second.named.back().image_path = "ui/shared.rgba";
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = 8;
    selection.packs = {first, second};
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    NamedSource src;
    host.remember_image_name(&src.tex, "ret_on");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() && drawn_pixels(recorder, 0) == std::vector<uint32_t>(2, kPxBlue),
            first_missing ? "A failed decode in one folder hid another folder's file"
                          : "A decode in one folder was reused for another folder's file");
    require(hud.decoded_bytes() == 8, "Two folders under one pack id were charged twice");
    host.forget_image_name(&src.tex);
  }

  // An already charged path opened from another folder is still capped by the
  // selection's limit, not by the global ceiling.
  {
    const auto big_folder = directory / "install-big";
    std::filesystem::create_directories(big_folder);
    write_mw3h(big_folder / "shared.rgba", 2, 2, 0, 0, 1, 1,
               {0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255});
    NamedSource src;
    sdlfe::HudLegacyBindingInput legacy;
    legacy.artwork.emplace(src.identity() + 1, legacy_image(kPxBlue, kPxYellow));
    legacy.image_paths.emplace(src.identity() + 1, "ui/shared.rgba");
    sdlfe::HudSelectedPackInput earlier, later;
    earlier.source = later.source = "capped-pack";
    earlier.legacy.push_back(legacy);
    add_named(later, "reticle/on", (big_folder / "shared.rgba").string(), 0, true);
    later.named.back().image_path = "ui/shared.rgba";
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = 8;
    selection.packs = {earlier, later};
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    host.remember_image_name(&src.tex, "ret_on");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() &&
                drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxRed, kPxGreen}),
            "An already charged path decoded a file above the selection limit");
    host.forget_image_name(&src.tex);
  }

  // Legacy images without a path label are rejected, not merged into one charge.
  {
    NamedSource src;
    sdlfe::HudLegacyBindingInput legacy;
    legacy.artwork.emplace(src.identity(), legacy_image(kPxBlue, kPxWhite));
    legacy.image_paths.emplace(src.identity(), "");
    sdlfe::HudSelectedPackInput pack;
    pack.source = "unlabeled";
    pack.legacy.push_back(legacy);
    sdlfe::HudArtworkSelection selection;
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 0, "An unlabeled legacy image was charged");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() &&
                drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxRed, kPxGreen}),
            "An unlabeled legacy image won a draw");
  }

  // Admission follows public-name order even when the caller supplies the reverse.
  {
    write_mw3h(pack_dir / "order.rgba", 2, 2, 0, 0, 1, 1,
               {0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255});
    sdlfe::HudSelectedPackInput pack;
    pack.source = "named-order";
    add_named(pack, "reticle/on", (pack_dir / "order.rgba").string(), 0, true);
    pack.named.back().image_path = "ui/reticle.rgba";
    add_named(pack, "compass/tape", (pack_dir / "order.rgba").string(), 1, true);
    pack.named.back().image_path = "ui/compass.rgba";
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = 16;
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    NamedSource src;
    host.remember_image_name(&src.tex, "hud_compass");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() && drawn_pixels(recorder, 0) == std::vector<uint32_t>(4, kPxBlue),
            "Named admission did not sort by public name");
    require(hud.decoded_bytes() == 16, "Named ordering bypassed the limit");
    host.forget_image_name(&src.tex);
  }

  // Reverse manifest order tests charging with one image fitting, and lookup
  // precedence independently when both same-pack bindings fit the budget.
  for (uint64_t limit : {8ULL, 16ULL}) {
    NamedSource src;
    sdlfe::HudLegacyBindingInput high, low;
    high.binding = 5;
    low.binding = 2;
    high.artwork.emplace(src.identity(), legacy_image(kPxRed, kPxRed));
    low.artwork.emplace(src.identity(), legacy_image(kPxBlue, kPxWhite));
    high.image_paths.emplace(src.identity(), "ui/high.rgba");
    low.image_paths.emplace(src.identity(), "ui/low.rgba");
    sdlfe::HudSelectedPackInput pack;
    pack.source = "legacy-order";
    pack.legacy = {high, low};
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = limit;
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == limit, "Legacy binding charges bypassed the limit");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() &&
                drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxBlue, kPxWhite}),
            limit == 8 ? "Legacy admission did not sort by binding index"
                       : "Legacy lookup did not preserve first-binding precedence");
  }

  // Each malformed value has ample budget, so only validation can exclude it.
  for (int fault = 0; fault < 5; ++fault) {
    NamedSource src;
    auto bad = legacy_image(kPxBlue, kPxWhite);
    if (fault == 0) bad->pixels.pop_back();
    if (fault == 1) bad->u0 = bad->u1;
    if (fault == 2) bad->u0 = std::numeric_limits<float>::quiet_NaN();
    if (fault == 3) bad->u0 = -0.1f;
    if (fault == 4) bad->u1 = 1.1f;
    sdlfe::HudLegacyBindingInput legacy;
    legacy.artwork.emplace(src.identity(), bad);
    legacy.image_paths.emplace(src.identity(), "ui/malformed.rgba");
    sdlfe::HudSelectedPackInput pack;
    pack.source = "malformed-with-headroom";
    pack.legacy.push_back(legacy);
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = 64;
    selection.packs.push_back(pack);
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == 0, "Malformed legacy value consumed budget with headroom");
    begin_mission(hud);
    zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
    require(hud.finish() &&
                drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxRed, kPxGreen}),
            "Malformed legacy value won a draw with budget headroom");
  }

  // Exclusions emit one useful line, with the relative label rather than an
  // installed filesystem location, for both exhausted budgets and bad files.
  for (bool missing : {false, true}) {
    sdlfe::HudSelectedPackInput pack;
    pack.source = "diagnostics";
    const auto file = pack_dir / (missing ? "missing.rgba" : "ret_on.rgba");
    add_named(pack, "reticle/on", file.string(), 0, true);
    pack.named.back().image_path = "ui/excluded.rgba";
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = missing ? 64 : 0;
    selection.packs.push_back(pack);
    StderrCapture capture(directory / "named-exclusion.log");
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    const auto log = capture.text();
    require(std::count(log.begin(), log.end(), '\n') == 1 &&
                log.find("GPU HUD: image ui/excluded.rgba from diagnostics") == 0 &&
                log.find("excluded") != std::string::npos &&
                log.find(file.string()) == std::string::npos,
            "Named exclusion did not emit one relative-path diagnostic");
    require(hud.decoded_bytes() == 0, "An excluded named record consumed budget");
  }

  // --- Shared decode budget: oversized first excluded, later smaller fits;
  //     shadowed records charged; a failed file charges zero; the same
  //     pack+path named/legacy charges once; legacy same identity from
  //     different paths is charged per path and capped.
  {
    const auto dir_c = directory / "packC";
    std::filesystem::create_directories(dir_c);
    write_mw3h(dir_c / "big.rgba", 2, 2, 0.f, 0.f, 1.f, 1.f,
               {kRed[0], kRed[1], kRed[2], kRed[3], kRed[0], kRed[1], kRed[2], kRed[3],
                kRed[0], kRed[1], kRed[2], kRed[3], kRed[0], kRed[1], kRed[2], kRed[3]});  // 16 B
    write_mw3h(dir_c / "mid.rgba", 1, 2, 0.f, 0.f, 1.f, 1.f,
               {kRed[0], kRed[1], kRed[2], kRed[3], kGreen[0], kGreen[1], kGreen[2],
                kGreen[3]});  // 8 B
    write_mw3h(dir_c / "small.rgba", 1, 1, 0.f, 0.f, 1.f, 1.f,
               {kBlue[0], kBlue[1], kBlue[2], kBlue[3]});  // 4 B
    const std::vector<uint32_t> kMid = {kPxRed, kPxGreen};

    {
      sdlfe::HudArtworkSelection selection;
      selection.decoded_limit_bytes = 12;
      sdlfe::HudSelectedPackInput pack;
      pack.source = "packC";
      add_named(pack, "reticle/on", (dir_c / "big.rgba").string(), 0, true);    // 16 > 12: excluded
      add_named(pack, "reticle/off", (dir_c / "mid.rgba").string(), 1, true);   // 8: fits
      add_named(pack, "reticle/over", (dir_c / "small.rgba").string(), 2, true);  // 4: fits
      selection.packs.push_back(pack);
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options, selection);
      require(hud.decoded_bytes() == 12,
              "The combined limit charged the wrong total (oversized first must be excluded)");
      NamedSource on, off, over;
      host.remember_image_name(&on.tex, "ret_on");
      host.remember_image_name(&off.tex, "ret_off");
      host.remember_image_name(&over.tex, "ret_over");
      begin_mission(hud);
      zrndr::blit16(&on.tex, 0, 0, 0, nullptr);
      zrndr::blit16(&off.tex, 3, 0, 0, nullptr);
      zrndr::blit16(&over.tex, 5, 0, 0, nullptr);
      require(hud.finish(), "Budget-limited frame fell back");
      require(drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxRed, kPxGreen}),
              "An oversized first record did not fall through to native");
      require(drawn_pixels(recorder, 1) == kMid, "The later smaller record did not fit and draw");
      require(drawn_pixels(recorder, 2) == std::vector<uint32_t>({kPxBlue}),
              "The last fitting record was not drawn");
      host.forget_image_name(&on.tex);
      host.forget_image_name(&off.tex);
      host.forget_image_name(&over.tex);
    }
    {
      // Shadowed images are charged too: both packs decode, the first wins.
      sdlfe::HudArtworkSelection selection;
      sdlfe::HudSelectedPackInput pack1;
      pack1.source = "pack1";
      add_named(pack1, "reticle/on", (dir_c / "mid.rgba").string(), 0, true);
      sdlfe::HudSelectedPackInput pack2;
      pack2.source = "pack2";
      add_named(pack2, "reticle/on", (dir_c / "small.rgba").string(), 0, true);
      selection.packs = {pack1, pack2};
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options, selection);
      require(hud.decoded_bytes() == 12, "A shadowed record was not charged");
      NamedSource src;
      host.remember_image_name(&src.tex, "ret_on");
      begin_mission(hud);
      zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
      require(hud.finish(), "Shadowed frame fell back");
      require(drawn_pixels(recorder, 0) == kMid, "The shadowing pack did not win");
      host.forget_image_name(&src.tex);
    }
    {
      // A failed file charges zero and falls through to native.
      sdlfe::HudArtworkSelection selection;
      sdlfe::HudSelectedPackInput pack;
      pack.source = "packCorrupt";
      add_named(pack, "reticle/on", (directory / "packB" / "corrupt.rgba").string(), 0, true);
      selection.packs.push_back(pack);
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options, selection);
      require(hud.decoded_bytes() == 0, "A failed file was charged");
      NamedSource src;
      host.remember_image_name(&src.tex, "ret_on");
      begin_mission(hud);
      zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
      require(hud.finish(), "Failed-file frame fell back");
      require(drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxRed, kPxGreen}),
              "A failed file did not fall through to native");
      host.forget_image_name(&src.tex);
    }
    {
      // Same pack+path named/legacy charged once; named wins, redundant recorded.
      NamedSource src;
      const uint64_t identity = src.identity();
      sdlfe::HudArtworkSelection selection;
      sdlfe::HudSelectedPackInput pack;
      pack.source = "packC";
      add_named(pack, "reticle/on", (dir_c / "mid.rgba").string(), 0, true);
      sdlfe::HudLegacyBindingInput legacy;
      legacy.binding = 7;
      legacy.artwork.emplace(identity, legacy_image(kPxYellow, kPxWhite));
      legacy.image_paths.emplace(identity, "mid.rgba");
      pack.legacy.push_back(legacy);
      selection.packs.push_back(pack);
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options, selection);
      require(hud.decoded_bytes() == 8, "A pack+path shared by named and legacy was charged twice");
      host.remember_image_name(&src.tex, "ret_on");
      begin_mission(hud);
      zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
      require(hud.finish(), "Shared-path named/legacy frame fell back");
      require(drawn_pixels(recorder, 0) == kMid, "Named did not win the shared path");
      require(hud.redundant_named_wins().size() == 1 &&
                  hud.redundant_named_wins()[0].legacy_binding == 7,
              "Shared-path named-over-legacy evidence missing");
      host.forget_image_name(&src.tex);
    }
    {
      // Same identity from different paths is charged per path, and the cap
      // excludes the second binding; a malformed supplied value is rejected.
      NamedSource src;
      const uint64_t identity = src.identity();
      sdlfe::HudArtworkSelection selection;
      selection.decoded_limit_bytes = 8;
      sdlfe::HudSelectedPackInput pack;
      pack.source = "packC";
      sdlfe::HudLegacyBindingInput first;
      first.binding = 0;
      first.artwork.emplace(identity, legacy_image(kPxGreen, kPxBlue));
      first.image_paths.emplace(identity, "legacy/a.rgba");
      pack.legacy.push_back(first);
      sdlfe::HudLegacyBindingInput second;
      second.binding = 1;
      second.artwork.emplace(identity, legacy_image(kPxRed, kPxRed));
      second.image_paths.emplace(identity, "legacy/b.rgba");
      pack.legacy.push_back(second);
      sdlfe::HudLegacyBindingInput malformed;
      malformed.binding = 2;
      auto bad = std::make_shared<platform::HudImage>();
      bad->width = 2;
      bad->height = 2;
      bad->pixels = {kPxRed, kPxRed};  // pixel count does not match w*h
      malformed.artwork.emplace(identity, bad);
      malformed.image_paths.emplace(identity, "legacy/c.rgba");
      auto null_image = std::shared_ptr<platform::HudImage>();
      malformed.artwork.emplace(identity + 1, null_image);
      malformed.image_paths.emplace(identity + 1, "legacy/d.rgba");
      pack.legacy.push_back(malformed);
      selection.packs.push_back(pack);
      Recorder recorder;
      sdlfe::GpuHud hud(recorder, options, selection);
      require(hud.decoded_bytes() == 8,
              "Legacy records were not charged per path or the cap was bypassed");
      begin_mission(hud);  // src is unnamed here: legacy matches by identity
      zrndr::blit16(&src.tex, 0, 0, 0, nullptr);
      require(hud.finish(), "Legacy-budget frame fell back");
      require(drawn_pixels(recorder, 0) == std::vector<uint32_t>({kPxGreen, kPxBlue}),
              "The first fitting legacy binding did not win");
    }
  }

  // --- Standalone loader combined ceiling: per-file skips with a diagnostic,
  //     smaller later files still load, all-excluded is an empty map (not an
  //     error), a truly empty input still throws, and the legacy default is
  //     unchanged. The selection limit only tightens the 512 MiB ceiling.
  {
    const auto root = directory / "budget-root";
    std::filesystem::create_directories(root);
    write_mw3h(root / "0000000000000001.rgba", 2, 2, 0.f, 0.f, 1.f, 1.f,
               {kRed[0], kRed[1], kRed[2], kRed[3], kRed[0], kRed[1], kRed[2], kRed[3],
                kRed[0], kRed[1], kRed[2], kRed[3], kRed[0], kRed[1], kRed[2], kRed[3]});  // 16 B
    write_mw3h(root / "0000000000000002.rgba", 1, 1, 0.f, 0.f, 1.f, 1.f,
               {kBlue[0], kBlue[1], kBlue[2], kBlue[3]});  // 4 B

    uint64_t bytes = 0;
    const auto all_excluded = platform::load_hud_artwork(root, &bytes, 2);
    require(all_excluded.empty() && bytes == 0,
            "A directory whose records exceed the combined budget did not return an empty map");
    bytes = 0;
    const auto fits_later = platform::load_hud_artwork(root, &bytes, 8);
    require(fits_later.size() == 1 && fits_later.count(2) == 1 && bytes == 4,
            "An oversized record was not skipped and the smaller later file did not load");
    const auto legacy_default = platform::load_hud_artwork(root);
    require(legacy_default.size() == 2, "The legacy load_hud_artwork default behavior changed");
    const auto empty_root = directory / "empty-root";
    std::filesystem::create_directories(empty_root);
    bytes = 0;
    rejects([&] { platform::load_hud_artwork(empty_root, &bytes, 8); });
    rejects([&] { platform::load_hud_artwork(empty_root); });

    sdlfe::HudOptions budget_options = options;
    budget_options.artwork = {root.string()};
    sdlfe::HudArtworkSelection selection;
    selection.decoded_limit_bytes = 8;
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, budget_options, selection);
    require(hud.decoded_bytes() == 4,
            "GpuHud did not charge the standalone root against its limit");

    bytes = platform::kHudDecodeLimitBytes - 4;
    const auto clamped = platform::load_hud_artwork(root, &bytes,
                                                    platform::kHudDecodeLimitBytes * 2);
    require(clamped.size() == 1 && clamped.count(2) == 1 &&
                bytes == platform::kHudDecodeLimitBytes,
            "Standalone loader did not clamp the combined ceiling at 512 MiB");
  }

  // Reuse one allocation for two distinct legacy charge paths. Only 256 MiB
  // of pixels is allocated, but their charges fill the actual 512 MiB ceiling.
  // This exercises the GpuHud clamp independently of the standalone loader.
  {
    auto large = std::make_shared<platform::HudImage>();
    large->width = large->height = 8192;
    large->pixels.resize(size_t(8192) * 8192);
    sdlfe::HudLegacyBindingInput legacy;
    legacy.artwork = {{1, large}, {2, large}, {3, legacy_image(kPxRed, kPxGreen)}};
    legacy.image_paths = {{1, "ui/large-a.rgba"}, {2, "ui/large-b.rgba"},
                          {3, "ui/overflow.rgba"}};
    sdlfe::HudSelectedPackInput pack;
    pack.source = "clamp";
    pack.legacy.push_back(legacy);
    sdlfe::HudArtworkSelection selection;
    selection.packs.push_back(pack);
    selection.decoded_limit_bytes = platform::kHudDecodeLimitBytes * 2;
    Recorder recorder;
    sdlfe::GpuHud hud(recorder, options, selection);
    require(hud.decoded_bytes() == platform::kHudDecodeLimitBytes,
            "GpuHud did not clamp the combined ceiling at 512 MiB");
  }

  // A directory can contain records which fit individually but not together.
  // Reserving only after decode would let a later record abort the whole HUD.
  {
    const auto root = directory / "standalone-cumulative";
    std::filesystem::create_directories(root);
    write_mw3h(root / "0000000000000001.rgba", 1, 1, 0, 0, 1, 1, kRed);
    write_mw3h(root / "0000000000000002.rgba", 1, 1, 0, 0, 1, 1, kGreen);
    uint64_t bytes = 0;
    const auto loaded = platform::load_hud_artwork(root, &bytes, 4);
    require(loaded.size() == 1 && loaded.count(1) == 1 && bytes == 4,
            "Standalone cumulative budget did not exclude the later record");
  }

  // Header-only admission must still enforce the legacy per-directory limit
  // when the combined budget is zero. These files need no pixel allocations
  // or reads: only their headers and declared lengths participate.
  {
    const auto root = directory / "standalone-input-limit";
    std::filesystem::create_directories(root);
    for (uint64_t identity : {1ULL, 2ULL}) {
      const auto path = root / (hex16(identity) + ".rgba");
      std::array<uint8_t, 28> header{};
      std::memcpy(header.data(), "MW3H", 4);
      const uint32_t dimension = 8192;
      const float end = 1;
      std::memcpy(header.data() + 4, &dimension, 4);
      std::memcpy(header.data() + 8, &dimension, 4);
      std::memcpy(header.data() + 20, &end, 4);
      std::memcpy(header.data() + 24, &end, 4);
      {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(header.data()), header.size());
        require(bool(out), "Cannot write limit-test header");
      }
      std::filesystem::resize_file(path, 28 + uint64_t(dimension) * dimension * 4);
    }
    write_mw3h(root / "0000000000000003.rgba", 1, 1, 0, 0, 1, 1, kRed);
    uint64_t bytes = 0;
    rejects([&] { platform::load_hud_artwork(root, &bytes, 0); });
    require(bytes == 0, "An excluded input decoded pixels or changed the byte charge");
  }

  // --- Generated images stay unnamed; the native HudPanel layout is unchanged.
  {
    mech3::HudPanel panel;
    panel.set_size(4, 3);
    require(panel.image != nullptr, "HudPanel::set_size made no image");
    require(host.image_name(panel.image) == nullptr, "A fresh HudPanel image acquired a name");
    panel.set_size(6, 5);
    require(panel.image->width == 6 && panel.image->height == 5,
            "HudPanel::set_size resize changed the image size");
    require(host.image_name(panel.image) == nullptr, "A resized HudPanel image acquired a name");
  }

  zrndr::target2d() = {};
}

void cpu_diagnostic_checks() {
  using Reason = cc::geometry::CpuReason;
  const RenderStateGuard render_state;
  constexpr int width = 64, height = 64, pitch = width * 2;
  std::vector<uint16_t> target(size_t(width) * height, 0);
  std::array<uint16_t, 4> tex_pixels{0xffff, 0x07e0, 0x001f, 0xf800};
  zimg::Texture tex{};
  tex.width = 2;
  tex.height = 2;
  tex.width_again = 2;
  tex.pixels = tex_pixels.data();
  const int32_t poly_pts[]{12, 30, 24, 30, 36, 40};
  const int32_t clip[4]{0, 0, width - 1, height - 1};
  sdlfe::HudOptions options{.text = false, .mode = "core-critical"};

  auto run_mission_frame = [&](cc::geometry::Mode mode) {
    Recorder recorder;
    recorder.mode = mode;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    hud.begin(target.data(), width, height, pitch, height);
    hud.image(&tex, 1, 1, 0, nullptr);
    hud.span(target.data() + 4 * width + 2, 10, 0x07e0);
    // Two adjacent pixels merge into a single stroke strip and must keep their label.
    hud.pixel(target.data() + 8 * width + 3, 0xffff);
    hud.pixel(target.data() + 8 * width + 4, 0xf800);
    require(hud.line(10, 12, 30, 24, 0x07e0, nullptr, 0),
            "HUD line producer declined valid diagnostic fixture");
    require(hud.line_list(poly_pts, 2, clip, 0x001f),
            "HUD polyline producer declined valid diagnostic fixture");
    require(hud.circle(32, 32, 10, 0xffe0, nullptr),
            "HUD circle producer declined valid diagnostic fixture");
    require(hud.finish(), "HUD finish failed in CPU diagnostic fixture");
    return recorder.draws;
  };

  const auto nonlegacy_draws = run_mission_frame(cc::geometry::Mode::partial);
  const auto legacy_draws = run_mission_frame(cc::geometry::Mode::legacy);
  require(nonlegacy_draws.size() >= 6 && nonlegacy_draws.size() == legacy_draws.size(),
          "Mission HUD CPU diagnostics changed draw count");

  // Textured image keeps sharp=true and default neutral diagnostic.
  require(nonlegacy_draws[0].state.sharp && nonlegacy_draws[0].state.texture >= 0 &&
              nonlegacy_draws[0].state.cpu_diagnostic.reason == Reason::none,
          "Textured HUD image changed sharp exemption or acquired a CPU reason");

  // Untextured span keeps sharp=false and receives screen-2d-canvas-rectangle.
  require(!nonlegacy_draws[1].state.sharp && nonlegacy_draws[1].state.texture == -1 &&
              nonlegacy_draws[1].state.depth_always && nonlegacy_draws[1].state.blend &&
              !nonlegacy_draws[1].state.depth_write &&
              nonlegacy_draws[1].state.cpu_diagnostic.reason ==
                  Reason::screen_2d_canvas_rectangle &&
              nonlegacy_draws[1].state.cpu_diagnostic.name_id ==
                  cc::geometry::CpuCensus::kStaticNameId &&
              platform::classify_cpu_draw(nonlegacy_draws[1].primitive,
                                          nonlegacy_draws[1].state) ==
                  Reason::screen_2d_canvas_rectangle &&
              std::strcmp(platform::fallback_cpu_draw_name(Reason::screen_2d_canvas_rectangle,
                                                           nonlegacy_draws[1].primitive),
                          "screen-2d-canvas-rectangle") == 0,
          "Untextured HUD span did not carry screen-2d-canvas-rectangle");

  // Merged pixel strip and tessellated line/polyline/circle batches keep sharp=false
  // and receive screen-2d-canvas-stroke.
  require(nonlegacy_draws[2].primitive == platform::Primitive::kStrip &&
              nonlegacy_draws[2].vertices.size() == 10,
          "Consecutive HUD pixels did not retain strip batching");
  for (size_t i = 2; i < nonlegacy_draws.size(); ++i) {
    const auto& draw = nonlegacy_draws[i];
    require(!draw.state.sharp && draw.state.texture == -1 && draw.state.depth_always &&
                draw.state.blend && !draw.state.depth_write &&
                draw.state.cpu_diagnostic.reason == Reason::screen_2d_canvas_stroke &&
                draw.state.cpu_diagnostic.name_id == cc::geometry::CpuCensus::kStaticNameId &&
                platform::classify_cpu_draw(draw.primitive, draw.state) ==
                    Reason::screen_2d_canvas_stroke &&
                std::strcmp(platform::fallback_cpu_draw_name(Reason::screen_2d_canvas_stroke,
                                                             draw.primitive),
                            "screen-2d-canvas-stroke") == 0,
            "HUD stroke command did not carry screen-2d-canvas-stroke");
  }

  // Legacy mode retains neutral diagnostics and identical rendering fields on every draw.
  for (size_t i = 0; i < legacy_draws.size(); ++i) {
    const auto& legacy = legacy_draws[i];
    const auto& modern = nonlegacy_draws[i];
    require(legacy.primitive == modern.primitive &&
                legacy.vertices.size() == modern.vertices.size() &&
                std::memcmp(legacy.vertices.data(), modern.vertices.data(),
                            legacy.vertices.size() * sizeof(platform::TLVertex)) == 0 &&
                legacy.state.sharp == modern.state.sharp &&
                legacy.state.texture == modern.state.texture &&
                legacy.state.blend == modern.state.blend &&
                legacy.state.depth_always == modern.state.depth_always &&
                legacy.state.depth_write == modern.state.depth_write &&
                legacy.state.filter == modern.state.filter &&
                legacy.state.address_u == modern.state.address_u &&
                legacy.state.address_v == modern.state.address_v &&
                legacy.state.cpu_diagnostic.reason == Reason::none &&
                legacy.state.cpu_diagnostic.name_id == cc::geometry::CpuCensus::kStaticNameId,
            "Legacy HUD finish lost neutral diagnostics or altered rendering fields");
  }

  // Sealed menu submit_menu path: commands retain value reasons across creation and
  // sealing, and gate propagation on the renderer's geometry mode at replay time.
  auto run_menu_frame = [&](cc::geometry::Mode record_mode, cc::geometry::Mode replay_mode) {
    Recorder recorder;
    recorder.mode = record_mode;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    require(hud.begin_menu(target.data(), width, height, pitch, height),
            "Menu begin failed in CPU diagnostic fixture");
    hud.image(&tex, 1, 1, 0, nullptr);
    hud.span(target.data() + 4 * width + 2, 8, 0x07e0);
    hud.pixel(target.data() + 8 * width + 3, 0xffff);
    hud.pixel(target.data() + 8 * width + 4, 0xf800);
    require(hud.seal_menu(), "Menu seal failed in CPU diagnostic fixture");
    recorder.mode = replay_mode;
    require(hud.submit_menu(nullptr, true), "Menu submit failed in CPU diagnostic fixture");
    return recorder.draws;
  };

  // Deferred command reasons survive sealing before a later partial-mode replay.
  const auto menu_modern = run_menu_frame(cc::geometry::Mode::partial, cc::geometry::Mode::partial);
  // Recorded in partial, replayed in legacy: legacy replay stays neutral.
  const auto menu_legacy = run_menu_frame(cc::geometry::Mode::partial, cc::geometry::Mode::legacy);
  const auto legacy_recorded = run_menu_frame(cc::geometry::Mode::legacy, cc::geometry::Mode::partial);
  for (const auto& draw : legacy_recorded)
    require(draw.state.cpu_diagnostic.reason == Reason::none,
            "Legacy command recording stored a census label before deferred replay");
  require(menu_modern.size() == 3 && menu_legacy.size() == 3,
          "Sealed menu CPU diagnostic fixture produced unexpected draw count");
  require(menu_modern[0].state.sharp && menu_modern[0].state.texture >= 0 &&
              menu_modern[0].state.cpu_diagnostic.reason == Reason::none &&
              !menu_modern[1].state.sharp && menu_modern[1].state.texture == -1 &&
              menu_modern[1].state.depth_always &&
              menu_modern[1].state.cpu_diagnostic.reason == Reason::screen_2d_canvas_rectangle &&
              menu_modern[1].state.cpu_diagnostic.name_id ==
                  cc::geometry::CpuCensus::kStaticNameId &&
              !menu_modern[2].state.sharp && menu_modern[2].state.texture == -1 &&
              menu_modern[2].state.depth_always &&
              menu_modern[2].primitive == platform::Primitive::kStrip &&
              menu_modern[2].state.cpu_diagnostic.reason == Reason::screen_2d_canvas_stroke &&
              menu_modern[2].state.cpu_diagnostic.name_id ==
                  cc::geometry::CpuCensus::kStaticNameId,
          "Sealed menu submit_menu did not retain or propagate canvas diagnostic reasons");
  for (size_t i = 0; i < menu_legacy.size(); ++i) {
    require(menu_legacy[i].primitive == menu_modern[i].primitive &&
                menu_legacy[i].vertices.size() == menu_modern[i].vertices.size() &&
                std::memcmp(menu_legacy[i].vertices.data(), menu_modern[i].vertices.data(),
                            menu_legacy[i].vertices.size() * sizeof(platform::TLVertex)) == 0 &&
                menu_legacy[i].state.sharp == menu_modern[i].state.sharp &&
                menu_legacy[i].state.texture == menu_modern[i].state.texture &&
                menu_legacy[i].state.blend == menu_modern[i].state.blend &&
                menu_legacy[i].state.depth_always == menu_modern[i].state.depth_always &&
                menu_legacy[i].state.depth_write == menu_modern[i].state.depth_write &&
                menu_legacy[i].state.filter == menu_modern[i].state.filter &&
                menu_legacy[i].state.cpu_diagnostic.reason == Reason::none &&
                menu_legacy[i].state.cpu_diagnostic.name_id ==
                    cc::geometry::CpuCensus::kStaticNameId,
            "Legacy menu submit_menu lost neutral diagnostics or altered rendering fields");
  }
}

void gpu_screen_2d_checks() {
  const RenderStateGuard render_state;
  using Reason = cc::geometry::CpuReason;
  using Kind = cc::geometry::Screen2DKind;
  constexpr int width = 96, height = 64, pitch = width * 2;
  std::vector<uint16_t> target(size_t(width) * height, 0);
  uint16_t sprite_pixels[4]{0xffff, 0xf800, 0x07e0, 0x001f};
  zimg::Texture tex{};
  tex.pixels = sprite_pixels;
  tex.width = 2;
  tex.height = 2;
  tex.width_again = 2;
  sdlfe::HudOptions options;
  options.mode = "core-critical";
  options.text = false;

  // 1. Legacy and cpu-reference retain CPU TL construction even when the renderer
  //    advertises GPU screen-2D capability.
  for (const auto mode : {cc::geometry::Mode::legacy, cc::geometry::Mode::cpu_reference}) {
    Recorder recorder;
    recorder.mode = mode;
    recorder.gpu_screen_2d = true;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    hud.begin(target.data(), width, height, pitch, height);
    hud.span(target.data() + 2 * width + 3, 6, 0x07e0);
    hud.pixel(target.data() + 5 * width + 4, 0xf800);
    require(hud.line(4, 10, 40, 22, 0x001f, nullptr, 0), "CPU-mode HUD line failed");
    require(hud.circle(48, 32, 10, 0xffff, nullptr), "CPU-mode HUD circle failed");
    require(hud.finish(), "CPU-mode HUD finish failed");
    require(recorder.screen_2d_submissions == 0 && recorder.screen_2d_batches.empty() &&
                recorder.draws.size() >= 4,
            "Legacy or cpu-reference mode unexpectedly used GPU screen-2D route");
    const auto expected_rect = mode == cc::geometry::Mode::legacy
                                   ? Reason::none
                                   : Reason::screen_2d_canvas_rectangle;
    require(recorder.draws[0].state.cpu_diagnostic.reason == expected_rect,
            "Legacy or cpu-reference rectangle diagnostic mismatch");
  }

  // 2. Partial and strict gpu modes route canvas rectangles and strokes to GPU 2D,
  //    coalesce compatible consecutive records, split on clip/kind/texture changes,
  //    and preserve exact order against interleaved textured sharp sprites.
  for (const auto mode : {cc::geometry::Mode::partial, cc::geometry::Mode::gpu}) {
    Recorder recorder;
    recorder.mode = mode;
    recorder.gpu_screen_2d = true;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    hud.begin(target.data(), width, height, pitch, height);
    const int32_t clip_a[4]{2, 2, 60, 50};
    const int32_t clip_b[4]{10, 10, 70, 55};
    const int32_t open_poly[]{12, 12, 30, 12, 30, 30};
    // The stroke contract rejects turns sharper than 90 degrees; a rectangle exercises closure.
    const int32_t closed_poly[]{16, 16, 40, 16, 40, 36, 16, 36, 16, 16};

    hud.image(&tex, 1, 1, 0, nullptr);                  // 'd' (sharp textured)
    hud.span(target.data() + 4 * width + 2, 8, 0x07e0); // 'g' rect batch 0 (rec 0)
    hud.span(target.data() + 5 * width + 2, 4, 0xf800); // 'g' rect batch 0 (rec 1, coalesced)
    hud.image(&tex, 8, 1, 0, nullptr);                  // 'd' (splits batches)
    hud.pixel(target.data() + 8 * width + 3, 0xffff);   // 'g' stroke-rect batch 1 (rec 0)
    hud.pixel(target.data() + 8 * width + 4, 0x001f);   // 'g' stroke-rect batch 1 (rec 1)
    require(hud.line(4, 12, 40, 20, 0x07e0, clip_a, 0), "GPU line 1 failed");
    require(hud.line(6, 14, 42, 22, 0xf800, clip_a, 0), "GPU line 2 failed");
    require(hud.line(12, 16, 50, 28, 0x001f, clip_b, 0), "GPU line 3 failed");
    require(hud.line_list(open_poly, 2, clip_b, 0xffff), "GPU open polyline failed");
    require(hud.line_list(closed_poly, 4, clip_b, 0x07e0), "GPU closed polyline failed");
    require(hud.circle(48, 32, 10, 0xffff, clip_b), "GPU circle failed");
    hud.image(&tex, 20, 1, 0, nullptr);                 // 'd' (trailing sharp textured)
    require(hud.finish(), "GPU-mode HUD finish failed");

    const std::vector<char> expected_order{'d', 'g', 'd', 'g', 'g', 'g', 'g', 'd'};
    require(recorder.order == expected_order,
            "GPU screen-2D draw order or batch splitting against interleaved textures failed");
    require(recorder.draws.size() == 3,
            "GPU screen-2D leaked untextured primitives onto CPU draw path");
    for (const auto& d : recorder.draws)
      require(d.state.sharp && d.state.texture >= 0,
              "Non-sharp draw reached CPU draw path in GPU screen-2D mode");

    require(recorder.screen_2d_batches.size() == 5, "Unexpected GPU screen-2D batch count");
    const auto& b0 = recorder.screen_2d_batches[0];
    require(b0.family == Reason::screen_2d_canvas_rectangle && b0.records.size() == 2 &&
                cc::geometry::screen_2d_kind(b0.records[0]) == Kind::rect &&
                b0.records[0].data0[0] == 2.f && b0.records[0].data0[1] == 4.f &&
                b0.records[0].data0[2] == 10.f && b0.records[0].data0[3] == 5.f &&
                b0.records[0].diffuse == 0xff00ff00u &&
                b0.records[1].diffuse == 0xffff0000u,
            "GPU screen-2D canvas rectangle batch mismatch");
    const auto& b1 = recorder.screen_2d_batches[1];
    require(b1.family == Reason::screen_2d_canvas_stroke && b1.records.size() == 2 &&
                cc::geometry::screen_2d_kind(b1.records[0]) == Kind::rect &&
                b1.records[0].data0[0] == 3.f && b1.records[0].data0[2] == 4.f &&
                b1.records[0].diffuse == 0xffffffffu &&
                b1.records[1].diffuse == 0xff0000ffu,
            "GPU screen-2D pixel batch mismatch");
    const auto& b2 = recorder.screen_2d_batches[2];
    require(b2.family == Reason::screen_2d_canvas_stroke && b2.records.size() == 2 &&
                cc::geometry::screen_2d_kind(b2.records[0]) == Kind::stroke_segment &&
                b2.clip.active && b2.clip.left == 2 && b2.clip.top == 2 &&
                b2.clip.right == 61 && b2.clip.bottom == 51,
            "GPU screen-2D clip-A line batch mismatch");
    const auto& b3 = recorder.screen_2d_batches[3];
    require(b3.family == Reason::screen_2d_canvas_stroke && b3.records.size() == 7 &&
                b3.clip.active && b3.clip.left == 10 && b3.clip.top == 10 &&
                b3.clip.right == 71 && b3.clip.bottom == 56,
            "GPU screen-2D clip-B stroke batch mismatch");
    const auto& b4 = recorder.screen_2d_batches[4];
    require(b4.family == Reason::screen_2d_canvas_stroke && !b4.records.empty() &&
                b4.records.size() == b4.records[0].segment_count * 3 &&
                cc::geometry::screen_2d_kind(b4.records[0]) == Kind::stroke_circle &&
                b4.records[0].segment_count >= 16u &&
                (b4.records[0].segment_count % 4u) == 0u,
            "GPU screen-2D circle batch mismatch");
  }

  // Forced fallback must retain the reference command topology and every TL byte,
  // including rounded clipped alpha and the open strip's reverse negative edge.
  for (int density : {1, 3}) {
    const auto capture = [&](bool fallback) {
      Recorder recorder;
      recorder.mode = fallback ? cc::geometry::Mode::partial : cc::geometry::Mode::cpu_reference;
      recorder.gpu_screen_2d = true;
      recorder.screen_2d_fallback = fallback;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
      zrndr::layer_cover() = {};
      hud.begin(target.data(), width, height, pitch, height * density);
      const int32_t clip[]{6, 6, 56, 56};
      const int32_t diagonal[]{10, 10, 24, 28, 40, 34};
      const int32_t closed[]{12, 12, 42, 12, 42, 44, 12, 44, 12, 12};
      require(hud.line(2, 12, 34, 42, 0x07ff, clip, 0), "Fallback clipped line rejected");
      require(hud.line_list(diagonal, 2, clip, 0xf800), "Fallback diagonal join rejected");
      require(hud.line_list(closed, 4, clip, 0xffff), "Fallback closed join rejected");
      require(hud.circle(54, 32, 10, 0x07e0, clip), "Fallback clipped circle rejected");
      hud.span(target.data() + 60 * width + 10, 8, 0xffff);
      hud.pixel(target.data() + 60 * width + 20, 0x07e0);
      hud.pixel(target.data() + 60 * width + 21, 0xf800);
      require(hud.finish(), "Fallback byte fixture finish failed");
      return recorder.draws;
    };
    const auto reference = capture(false), fallback = capture(true);
    require(reference.size() == fallback.size(), "Fallback changed reference command count");
    for (size_t i = 0; i < reference.size(); ++i) {
      require(reference[i].primitive == fallback[i].primitive &&
                  reference[i].vertices.size() == fallback[i].vertices.size() &&
                  std::memcmp(reference[i].vertices.data(), fallback[i].vertices.data(),
                              reference[i].vertices.size() * sizeof(platform::TLVertex)) == 0,
              "Fallback stroke TL bytes or topology differed from reference");
    }
  }

  // Charge the same clipped expansion and source command budget, even when
  // the GPU uses one compact batch. Probe the actual exhaustion boundary.
  for (int shape : {0, 1, 2, 3, 4, 5}) {
    const auto admitted = [&](bool gpu) {
      Recorder recorder;
      recorder.mode = gpu ? cc::geometry::Mode::partial : cc::geometry::Mode::cpu_reference;
      recorder.gpu_screen_2d = true;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
      zrndr::layer_cover() = {};
      hud.begin(target.data(), width, height, pitch, height);
      const int32_t clip[]{6, 6, 56, 56};
      unsigned count = 0;
      while (count < 10000) {
        const int32_t open[]{10, 20, 30, 20, 30, 40};
        const int32_t closed[]{10, 20, 30, 20, 30, 40, 10, 40, 10, 20};
        bool accepted = false;
        switch (shape) {
        case 0: accepted = hud.line(2, 12, 34, 42, 0xffff, clip, 0); break;
        case 1: accepted = hud.circle(54, 32, 10, 0xffff, clip); break;
        case 2: accepted = hud.line(12, 20, 34, 42, 0xffff, clip, 0); break;
        case 3: accepted = hud.circle(30, 32, 10, 0xffff, clip); break;
        case 4: accepted = hud.line_list(open, 2, clip, 0xffff); break;
        case 5: accepted = hud.line_list(closed, 4, clip, 0xffff); break;
        }
        if (!accepted)
          break;
        ++count;
      }
      hud.cancel();
      require(count < 10000, "Stroke budget fixture never reached the limit");
      return count;
    };
    require(admitted(false) == admitted(true), "GPU stroke budget differs from reference");
  }

  // 3. Clipped/degenerate stroke rejection equivalence between legacy and GPU 2D.
  {
    const int32_t tight_clip[4]{30, 30, 40, 40};
    auto check_degenerate = [&](cc::geometry::Mode mode, bool gpu_2d) {
      Recorder recorder;
      recorder.mode = mode;
      recorder.gpu_screen_2d = gpu_2d;
      sdlfe::GpuHud hud(recorder, options);
      zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
      zrndr::layer_cover() = {};
      hud.begin(target.data(), width, height, pitch, height);
      const bool line_accepted = hud.line(20, 29, 29, 20, 0xffff, tight_clip, 0);
      const bool circle_accepted = hud.circle(35, 35, 25, 0xffff, tight_clip);
      const bool zero_line = hud.line(35, 35, 35, 35, 0xffff, tight_clip, 0);
      const int32_t acute_poly[]{32, 32, 38, 32, 33, 33};
      const bool acute_accepted = hud.line_list(acute_poly, 2, tight_clip, 0xffff);
      hud.cancel();
      return std::array<bool, 4>{line_accepted, circle_accepted, zero_line, acute_accepted};
    };
    const auto legacy_res = check_degenerate(cc::geometry::Mode::legacy, false);
    const auto gpu_res = check_degenerate(cc::geometry::Mode::gpu, true);
    require(legacy_res == gpu_res && !gpu_res[0] && !gpu_res[1] && !gpu_res[2] && !gpu_res[3],
            "Degenerate/clipped stroke rejection differed between legacy and GPU 2D");
  }

  // 4. Sealed menu submit_menu scales GPU screen-2D rectangles identically to CPU vertices.
  {
    Recorder recorder;
    recorder.mode = cc::geometry::Mode::partial;
    recorder.gpu_screen_2d = true;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    require(hud.begin_menu(target.data(), width, height, pitch, height),
            "Menu begin failed in GPU 2D scaling check");
    hud.span(target.data() + 4 * width + 10, 8, 0x07e0);
    require(hud.seal_menu(), "Menu seal failed in GPU 2D scaling check");
    const platform::MenuBackgroundLayerRect dest{100.f, 50.f, float(width * 2), float(height * 2)};
    require(hud.submit_menu(&dest, true), "Menu submit failed in GPU 2D scaling check");
    require(recorder.screen_2d_batches.size() == 1 && recorder.draws.empty(),
            "Menu GPU 2D rectangle did not stay on GPU 2D path");
    const auto& r = recorder.screen_2d_batches[0].records[0];
    require(r.data0[0] == 120.f && r.data0[1] == 58.f &&
                r.data0[2] == 136.f && r.data0[3] == 60.f,
            "Menu submit_menu did not scale GPU 2D rectangle coordinates");
  }

  // 5. Partial fallback expands to counted CPU draws; strict gpu failure throws visibly.
  {
    Recorder recorder;
    recorder.mode = cc::geometry::Mode::partial;
    recorder.gpu_screen_2d = true;
    recorder.screen_2d_fallback = true;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    hud.begin(target.data(), width, height, pitch, height);
    hud.span(target.data() + 2 * width + 2, 5, 0x07e0);
    require(hud.line(4, 10, 30, 18, 0xf800, nullptr, 0), "Fallback line failed");
    require(hud.finish(), "Partial fallback HUD finish failed");
    require(recorder.screen_2d_batches.empty() && recorder.draws.size() >= 2 &&
                recorder.draws[0].state.cpu_diagnostic.reason == Reason::screen_2d_canvas_rectangle &&
                recorder.draws[1].state.cpu_diagnostic.reason == Reason::screen_2d_canvas_stroke,
            "Partial-mode GPU 2D fallback did not emit named CPU draws");
  }
  {
    Recorder recorder;
    recorder.mode = cc::geometry::Mode::gpu;
    recorder.gpu_screen_2d = true;
    recorder.screen_2d_strict_fail = true;
    sdlfe::GpuHud hud(recorder, options);
    zrndr::target2d() = {reinterpret_cast<uint8_t*>(target.data()), width, height, pitch, 6};
    zrndr::layer_cover() = {};
    hud.begin(target.data(), width, height, pitch, height);
    hud.span(target.data() + 2 * width + 2, 5, 0x07e0);
    bool threw = false;
    try {
      hud.finish();
    } catch (const std::runtime_error& err) {
      threw = std::string_view(err.what()).find("screen-2d-canvas-rectangle") !=
              std::string_view::npos;
    }
    require(threw, "Strict gpu mode did not fail visibly on GPU 2D rejection");
  }
}
}  // namespace
int main(int argc, char **argv) {
    const auto directory =
        std::filesystem::temp_directory_path() /
        std::filesystem::path("mw3-hud-check-" + std::to_string(SDL_GetPerformanceCounter()));
    try {
        const bool geometry_only = argc == 2 && std::string(argv[1]) == "--geometry-only";
        if (geometry_only) {
            geometry_canvas_checks();
            geometry_drawing_checks();
            cpu_diagnostic_checks();
            gpu_screen_2d_checks();
        } else {
            startup_selection_checks(directory / "startup-selection");
            const bool named_only = argc == 2 && std::string(argv[1]) == "--named-only";
            if (named_only) {
                named_artwork_checks(directory);
            } else {
                named_artwork_checks(directory);
                artwork_checks(directory);
                unchanged_image_checks();
                drawing_checks();
                geometry_canvas_checks();
                geometry_drawing_checks();
                cpu_diagnostic_checks();
                gpu_screen_2d_checks();
                menu_ripple_checks();
                menu_background_checks(directory);
                observation_checks();
                stage_b_primitive_checks(directory);
                part1_live_menu_checks(directory);
                if (argc == 3 && std::string(argv[1]) == "--fonts")
                    text_checks(argv[2]);
                else
                    require(argc == 1,
                            "usage: mw3hud_checks [--geometry-only] [--named-only] [--fonts DIR]");
            }
        }
        std::filesystem::remove_all(directory);
        std::puts("HUD payload, identity, ordering, ownership, clipping, native shadow and FP "
                  "checks passed");
        return 0;
    } catch (const std::exception &error) {
        std::filesystem::remove_all(directory);
        std::fprintf(stderr, "HUD check failed: %s\n", error.what());
        return 1;
    }
}
