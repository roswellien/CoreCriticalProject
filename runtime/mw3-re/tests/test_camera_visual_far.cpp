#include "check.h"

#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_world.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zrender/zrndr_fog.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "gamez/zvideo/zvid_format.h"
#include "mech3/options.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {
constexpr float kAuthoredFar = 800.0f;
std::vector<std::string> g_visual_far_log_lines;
std::chrono::steady_clock::time_point g_visual_far_test_now{};

std::chrono::steady_clock::time_point visual_far_test_clock_now() {
  return g_visual_far_test_now;
}

void advance_visual_far_test_clock() {
  g_visual_far_test_now += std::chrono::seconds(1);
}

void capture_visual_far_log(const char* line) {
  g_visual_far_log_lines.emplace_back(line);
}

struct VisualFarLogSinkGuard {
  zcls::VisualFarLogSink previous_sink = nullptr;

  VisualFarLogSinkGuard() {
    g_visual_far_log_lines.clear();
    previous_sink = zcls::set_visual_far_log_sink(capture_visual_far_log);
  }

  ~VisualFarLogSinkGuard() {
    zcls::set_visual_far_log_sink(previous_sink);
    g_visual_far_log_lines.clear();
  }
};

struct VisualFarLogClockGuard {
  zcls::VisualFarLogNow previous_clock = nullptr;

  VisualFarLogClockGuard() {
    g_visual_far_test_now = {};
    previous_clock = zcls::set_visual_far_log_clock_for_testing(visual_far_test_clock_now);
  }

  ~VisualFarLogClockGuard() {
    zcls::set_visual_far_log_clock_for_testing(previous_clock);
  }
};

struct CameraFrame {
  unsigned requested_far;
  float position[3];
  float pitch, yaw;
  float horizontal_fov, vertical_fov;
};

void expect_far_state(zcls::Camera& camera, const CameraFrame& frame, float far_z) {
  EXPECT(camera.get<float>(0xb4) == kAuthoredFar);
  EXPECT(camera.get<float>(0x110) == -far_z);
  const float half_width = std::tan(frame.horizontal_fov * 0.5f) * far_z;
  const float half_height = std::tan(frame.vertical_fov * 0.5f) * far_z;
  const float expected_corners[12] = {
      half_width, -half_height, -far_z, -half_width, -half_height, -far_z,
      half_width, half_height, -far_z, -half_width, half_height, -far_z};
  for (int i = 0; i < 12; ++i)
    EXPECT(std::abs(camera.floats(0x108)[i] - expected_corners[i]) < 0.001f);

  // Compute the forward vector from the requested pose, independently of the
  // cached world matrix. A stale direction must not satisfy the plane check.
  const float direction[3] = {-std::sin(frame.yaw) * std::cos(frame.pitch),
                              std::sin(frame.pitch),
                             -std::cos(frame.yaw) * std::cos(frame.pitch)};
  for (int i = 0; i < 3; ++i) {
    EXPECT(std::abs(camera.floats(0x2c)[i] - frame.position[i]) < 0.001f);
    EXPECT(std::abs(camera.floats(0x74)[i] - direction[i]) < 0.00001f);
    const float expected_point = frame.position[i] + direction[i] * far_z;
    EXPECT(std::abs(camera.floats(0xc4)[i] - expected_point) < 0.001f);
  }
}

// An empty authored partition exercises render_world's real VisualRenderScope
// and camera_update without game assets, graphics output or test-only camera APIs.
struct CameraFixture {
  mech3::Rect old_render = mech3::render();
  unsigned old_far = zcls::visual_far_request();
  zmth::MatrixStack old_stack = zmth::matrix_stack();
  zmth::View old_view = zmth::view();
  zmth::Projection old_projection = zmth::projection();
  std::unique_ptr<zcls::SceneWalk> old_walk =
      std::make_unique<zcls::SceneWalk>(zcls::scene_walk());
  zcls::WorldRenderHooks old_hooks = zcls::world_render_hooks();
  zmod::WalkState old_model_walk = zmod::walk_state();
  zmod::DrawState old_draw = zmod::draw_state();
  zmod::Lighting old_lighting = zmod::lighting();
  zmod::LightList old_lights = zmod::light_list();
  zmod::Zones old_zones = zmod::zones();
  zmod::ViewPolygon old_polygon = zmod::view_polygon();
  platform::Render3D* old_renderer = zvid::render3d();
  platform::ProducerView old_metadata{};
  zcls::Node camera_node{}, window_node{}, world_node{};
  zcls::Camera camera{};
  zcls::Window window{};
  zcls::World world{};
  zcls::Partition partitions[25]{};
  zcls::Partition* rows[5]{};
  const CameraFrame* frame = nullptr;
  int observed_passes = 0;

  CameraFixture() {
    {
      zvid::ProducerPurposeScope request(platform::ProducerPurpose::MainWorld);
      zvid::ProducerWorldScope scope;
      scope.begin_emission();
      old_metadata = zvid::capture_producer_view();
    }
    zvid::set_render3d(nullptr);
    zmth::reset_stack();
    zcls::scene_walk().reset();
    zcls::world_render_hooks() = {};
    zmod::walk_state() = {};
    mech3::set_render_origin(0, 0);
    mech3::set_render_size(3440, 1440);
    zmod::draw_state().shadows = 0;
    zmod::zones().mode = 0;

    camera_node.put<int32_t>(0x34, 1);
    camera_node.data = &camera;
    window_node.put<int32_t>(0x34, 3);
    window_node.data = &window;
    world_node.put<int32_t>(0x34, 2);
    world_node.data = &world;
    camera.nodes[0] = &world_node;
    camera.nodes[1] = &window_node;
    for (std::size_t row = 0; row < std::size(rows); ++row)
      rows[row] = &partitions[row * std::size(rows)];
    camera.put(0xd8, 1.0f);
    camera.put(0xdc, 1.0f);
    EXPECT(zcls::camera_set_clip(&camera_node, 1.0f, kAuthoredFar) == 0);
    window.put<int32_t>(8, 3440);
    window.put<int32_t>(12, 1440);
    world.rows = rows;
    world.put(0x34, -2000.0f);
    world.put(0x38, -2000.0f);
    world.put(0x44, 2000.0f);
    world.put(0x48, 2000.0f);
    world.put(0x64, 4000.0f);
    world.put(0x68, 4000.0f);
    world.put(0x74, 1.0f / 4000.0f);
    world.put(0x78, 1.0f / 4000.0f);
    world.put<int32_t>(0x88, 1);
    world.put<int32_t>(0x8c, 1);

    auto& hooks = zcls::world_render_hooks();
    hooks.ctx = this;
    hooks.begin_scene = [](void* context) {
      auto& fixture = *static_cast<CameraFixture*>(context);
      ++fixture.observed_passes;
      const float render_far = static_cast<float>(fixture.frame->requested_far);
      EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == render_far);
      expect_far_state(fixture.camera, *fixture.frame, render_far);
    };
  }

  ~CameraFixture() {
    zmod::retire_world_lights(&world);
    zcls::set_visual_far_request(old_far);
    zmth::matrix_stack() = old_stack;
    zmth::view() = old_view;
    zmth::projection() = old_projection;
    zcls::scene_walk() = *old_walk;
    zcls::world_render_hooks() = old_hooks;
    zmod::walk_state() = old_model_walk;
    mech3::render() = old_render;
    zmod::draw_state() = old_draw;
    zmod::lighting() = old_lighting;
    zmod::light_list() = old_lights;
    zmod::zones() = old_zones;
    zmod::view_polygon() = old_polygon;
    zvid::set_producer_camera_rect(old_metadata.camera_rect.x, old_metadata.camera_rect.y,
        old_metadata.camera_rect.width, old_metadata.camera_rect.height,
        old_metadata.camera_rect_available);
    zvid::set_render3d(old_renderer);
  }
};
}  // namespace

TEST(view_distance_restores_render_camera_far_state) {
  CameraFixture fixture;
  VisualFarLogClockGuard clock_guard;
  VisualFarLogSinkGuard log_sink_guard;
  zcls::world_render_hooks().begin_scene = [](void* context) {
    auto& fixture = *static_cast<CameraFixture*>(context);
    ++fixture.observed_passes;
    const float render_far = static_cast<float>(fixture.frame->requested_far);
    EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == render_far);
    expect_far_state(fixture.camera, *fixture.frame, render_far);
    constexpr zcls::ViewDistanceOption expected_edges[] = {
        {800, 700}, {1200, 1050}, {1600, 1450}, {2400, 2250}, {3200, 3050}};
    bool matched = false;
    for (const auto& option : expected_edges) {
      if (option.view_distance != fixture.frame->requested_far) continue;
      EXPECT(zmod::render_fog_edge().start == option.fog_start);
      EXPECT(zmod::render_fog_edge().inverse_range ==
             1.0f / (render_far - option.fog_start));
      matched = true;
    }
    EXPECT(matched);
  };
  EXPECT(fixture.camera.get<float>(0x110) == 0.0f);
  for (int i = 0; i < 3; ++i) EXPECT(fixture.camera.floats(0xc4)[i] == 0.0f);

  const CameraFrame frames[] = {
      {1200, {10.0f, 30.0f, 20.0f}, 0.0f, 0.0f, 1.0f, 0.8f},
      {1200, {80.0f, 45.0f, -40.0f}, 0.2f, 0.7f, 1.0f, 0.8f},
      {1600, {80.0f, 45.0f, -40.0f}, -0.1f, -0.5f, 0.9f, 0.6f},
      {800, {-20.0f, 25.0f, 60.0f}, 0.1f, 0.3f, 0.9f, 0.6f},
      {2400, {-20.0f, 25.0f, 60.0f}, 0.1f, 0.3f, 0.9f, 0.6f},
      {3200, {-20.0f, 25.0f, 60.0f}, 0.1f, 0.3f, 0.9f, 0.6f}};
  for (std::size_t frame_index = 0; frame_index < std::size(frames); ++frame_index) {
    const auto& frame = frames[frame_index];
    fixture.frame = &frame;
    zcls::set_visual_far_request(frame.requested_far);
    EXPECT(zcls::camera_set_position(&fixture.camera_node, frame.position[0],
        frame.position[1], frame.position[2]) == 0);
    EXPECT(zcls::camera_set_rotation(&fixture.camera_node, frame.pitch, frame.yaw, 0.0f) == 0);
    if (fixture.camera.get<float>(0xe8) != frame.horizontal_fov ||
        fixture.camera.get<float>(0xec) != frame.vertical_fov) {
      EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node, frame.horizontal_fov,
          frame.vertical_fov) == 0);
    }
    // render_world constructs the private scope BEFORE its camera_update call.
    // Check immediately on return, before another update could hide bad restoration.
    if (frame_index >= 2) advance_visual_far_test_clock();
    EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    // The first two frames share one logged state; each later request changes it once.
    const std::size_t expected_log_count = frame_index < 2 ? 1 : frame_index;
    EXPECT(g_visual_far_log_lines.size() == expected_log_count);
    EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == kAuthoredFar);
    expect_far_state(fixture.camera, frame, kAuthoredFar);
    EXPECT(!zcls::visual_far_corners_need_update(false, kAuthoredFar,
        fixture.camera.get<float>(0x110)));
    EXPECT(fixture.camera.get<int32_t>(0xf8) == 0);

    zmth::Mat34 local;
    zmth::push(&local);
    EXPECT(zcls::camera_update(&fixture.camera_node) == 0);
    zmth::pop();
    expect_far_state(fixture.camera, frame, kAuthoredFar);
  }
  EXPECT(g_visual_far_log_lines.size() == 5);
  EXPECT(g_visual_far_log_lines.at(0).find(
             "requested 1200, authored 800, expanded 1.2e+03") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(0).find(
             "full viewport 1 (window 3440x1440, render 3440x1440)") !=
         std::string::npos);
  EXPECT(g_visual_far_log_lines.at(0).find(
             "extended 1, default-800 fog-only 0; camera main") !=
         std::string::npos);
  EXPECT(g_visual_far_log_lines.at(1).find(
             "requested 1600, authored 800, expanded 1.6e+03") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(2).find(
             "requested 800, authored 800, expanded 800") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(2).find(
             "extended 0, default-800 fog-only 1; camera main") !=
         std::string::npos);
  EXPECT(fixture.observed_passes == 6);
}

// Issue 467: a zoom window clamped at a screen edge can be 0 wide for a frame.
// Drawing it wrote a zero focal length into the shared projection, and the
// Vulkan local lights then threw "invalid projection" and ended the game. A
// camera whose window has no area must draw nothing and leave the shared
// projection, view and draw state as they were.
TEST(empty_camera_window_skips_drawing) {
  CameraFixture fixture;
  int scene_calls = 0;
  auto& hooks = zcls::world_render_hooks();
  hooks.ctx = &scene_calls;
  hooks.begin_scene = [](void* context) { ++*static_cast<int*>(context); };
  hooks.end_scene = [](void* context) { ++*static_cast<int*>(context); };
  EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node, 1.0f, 0.8f) == 0);

  struct WindowSize {
    int32_t width, height;
  };
  constexpr WindowSize empty_sizes[] = {{0, 6}, {6, 0}, {-4, 6}};
  for (const WindowSize& size : empty_sizes) {
    // A known, valid projection first, so a skipped draw is told apart from one
    // that rewrote the same values.
    fixture.window.put<int32_t>(8, 3440);
    fixture.window.put<int32_t>(12, 1440);
    zmod::set_camera(&fixture.camera);
    fixture.window.put<int32_t>(8, size.width);
    fixture.window.put<int32_t>(12, size.height);
    const zmth::Projection projection_before = zmth::projection();
    const zmth::View view_before = zmth::view();
    const zmod::DrawState draw_before = zmod::draw_state();
    scene_calls = 0;

    EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    EXPECT(zcls::render_subtree(&fixture.camera_node, &fixture.world_node, 1, false) == 0);
    zmod::set_camera(&fixture.camera);

    EXPECT(scene_calls == 0);
    EXPECT(std::memcmp(&zmth::projection(), &projection_before, sizeof projection_before) == 0);
    EXPECT(std::memcmp(&zmth::view(), &view_before, sizeof view_before) == 0);
    // DrawState has padding, so it is compared by the fields set_camera writes.
    EXPECT(zmod::draw_state().camera_data == draw_before.camera_data);
    EXPECT(zmod::draw_state().clip.far_z == draw_before.clip.far_z);
    EXPECT(std::memcmp(&zmod::draw_state().point_rect, &draw_before.point_rect,
               sizeof draw_before.point_rect) == 0);
  }
}

TEST(puffer_camera_restores_on_exception) {
  CameraFixture fixture;
  EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node, 1.0f, 0.8f) == 0);
  zcls::world_render_hooks().begin_scene = nullptr;
  auto* before = zcls::puffer_step_camera();
  zcls::world_render_hooks().puffers = [](void* ctx) {
    EXPECT(zcls::puffer_step_camera() == &static_cast<CameraFixture*>(ctx)->camera_node);
    throw 997;
  };
  try {
    zcls::render_world(&fixture.camera_node, 0);
    EXPECT(false);
  } catch (int code) {
    EXPECT(code == 997);
    EXPECT(zcls::puffer_step_camera() == before);
  }
}

TEST(default_visual_far_covers_only_full_viewport_fog) {
  CameraFixture fixture;
  VisualFarLogClockGuard clock_guard;
  VisualFarLogSinkGuard log_sink_guard;
  EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node, 1.0f, 0.8f) == 0);
  const zmod::Fog old_fog = zmod::fog();
  zmod::fog_set_on(1);
  zmod::fog_set_linear(1);
  zmod::fog_set_near(300.0f);
  zmod::fog_set_far(800.0f);
  const zmod::Fog authored_fog = zmod::fog();
  zcls::set_visual_far_request(800);

  auto& hooks = zcls::world_render_hooks();
  hooks.begin_scene = [](void* context) {
    auto& fixture = *static_cast<CameraFixture*>(context);
    ++fixture.observed_passes;
    EXPECT(&zmod::render_fog() != &zmod::fog());
    // POPIN-A preserves the authored haze; POPIN-B owns #368's default edge band.
    EXPECT(zmod::render_fog().near_range == 300.0f);
    EXPECT(zmod::render_fog_edge().start == 700.0f);
    EXPECT(zmod::render_fog().far_range == 800.0f);
    EXPECT(zmod::fog().on == 1);
    EXPECT(zmod::fog().linear == 1);
    EXPECT(zmod::fog().near_range == 300.0f);
    EXPECT(zmod::fog().far_range == 800.0f);
  };
  EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  EXPECT(&zmod::render_fog() == &zmod::fog());

  const CameraFrame expanded_frame = {1600, {10.0f, 30.0f, 20.0f},
                                      0.0f, 0.0f, 1.0f, 0.8f};
  advance_visual_far_test_clock();
  fixture.frame = &expanded_frame;
  zcls::set_visual_far_request(expanded_frame.requested_far);
  hooks.begin_scene = [](void* context) {
    auto& fixture = *static_cast<CameraFixture*>(context);
    ++fixture.observed_passes;
    EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == 1600.0f);
    EXPECT(fixture.camera.get<float>(0x110) == -1600.0f);
    EXPECT(zmod::draw_state().clip.far_z == 1600.0f);
    EXPECT(zmod::render_fog().near_range == 600.0f);
    EXPECT(zmod::render_fog_edge().start == 1450.0f);
    EXPECT(zmod::render_fog().far_range == 1600.0f);
  };
  EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == kAuthoredFar);

  fixture.window.put<int32_t>(8, 90);
  fixture.window.put<int32_t>(12, 90);
  hooks.begin_scene = [](void* context) {
    auto& fixture = *static_cast<CameraFixture*>(context);
    ++fixture.observed_passes;
    EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == kAuthoredFar);
    EXPECT(&zmod::render_fog() == &zmod::fog());
  };
  EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  EXPECT(zcls::visual_far_for_render(&fixture.camera, kAuthoredFar) == kAuthoredFar);

  zcls::set_visual_far_request(800);
  fixture.window.put<int32_t>(8, 1720);
  fixture.window.put<int32_t>(12, 720);
  hooks.begin_scene = [](void* context) {
    auto& fixture = *static_cast<CameraFixture*>(context);
    ++fixture.observed_passes;
    EXPECT(&zmod::render_fog() == &zmod::fog());
    EXPECT(zmod::render_fog().near_range == 300.0f);
    EXPECT(zmod::render_fog().far_range == 800.0f);
  };
  {
    zcls::ScopedZoomVisualFar zoom(&fixture.camera);
    EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    EXPECT(&zmod::render_fog() == &zmod::fog());
  }
  EXPECT(fixture.observed_passes == 4);
  EXPECT(g_visual_far_log_lines.size() == 4);
  EXPECT(g_visual_far_log_lines.at(0).find(
             "scoped fog 300..800, mission fog linear 1 on 1") !=
         std::string::npos);
  EXPECT(g_visual_far_log_lines.at(1).find(
             "scoped fog 600..1.6e+03, mission fog linear 1 on 1") !=
         std::string::npos);
  EXPECT(g_visual_far_log_lines.at(3).find(
             "requested 800, authored 800, expanded 800") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(3).find("camera zoom") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(3).find(
             "scoped fog 300..800, mission fog linear 1 on 1") !=
         std::string::npos);
  EXPECT(zmod::fog().near_range == authored_fog.near_range);
  EXPECT(zmod::fog().far_range == authored_fog.far_range);
  zmod::fog() = old_fog;
}

TEST(view_distance_log_deduplicates_each_camera_class) {
  CameraFixture fixture;
  VisualFarLogClockGuard clock_guard;
  VisualFarLogSinkGuard log_sink_guard;
  const CameraFrame frame = {1200, {10.0f, 30.0f, 20.0f},
                             0.0f, 0.0f, 1.0f, 0.8f};

  auto render_frame = [&](unsigned requested_far, bool zoom, int32_t viewport_width,
                          int32_t viewport_height) {
    CameraFrame active_frame = frame;
    active_frame.requested_far = requested_far;
    fixture.frame = &active_frame;
    zcls::set_visual_far_request(requested_far);
    EXPECT(zcls::camera_set_position(&fixture.camera_node, active_frame.position[0],
        active_frame.position[1], active_frame.position[2]) == 0);
    EXPECT(zcls::camera_set_rotation(&fixture.camera_node, active_frame.pitch,
        active_frame.yaw, 0.0f) == 0);
    EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node,
        active_frame.horizontal_fov, active_frame.vertical_fov) == 0);
    fixture.window.put<int32_t>(8, viewport_width);
    fixture.window.put<int32_t>(12, viewport_height);
    if (zoom) {
      zcls::ScopedZoomVisualFar zoom_scope(&fixture.camera);
      EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    } else {
      EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    }
  };

  render_frame(1200, false, 3440, 1440);
  render_frame(1200, true, 3440, 1440);
  render_frame(1200, false, 3440, 1440);
  render_frame(1200, true, 3440, 1440);
  EXPECT(g_visual_far_log_lines.size() == 2);
  EXPECT(g_visual_far_log_lines.at(0).find("camera main") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(1).find("camera zoom") != std::string::npos);

  advance_visual_far_test_clock();
  render_frame(1600, false, 3440, 1440);
  render_frame(1600, true, 3440, 1440);
  render_frame(1600, false, 3440, 1440);
  render_frame(1600, true, 3440, 1440);
  EXPECT(g_visual_far_log_lines.size() == 4);

  advance_visual_far_test_clock();
  render_frame(800, false, 90, 90);
  render_frame(800, false, 90, 90);
  EXPECT(g_visual_far_log_lines.size() == 5);
  render_frame(800, false, 1720, 720);
  render_frame(800, false, 1720, 720);
  EXPECT(g_visual_far_log_lines.size() == 6);
  EXPECT(g_visual_far_log_lines.at(4).find("camera other") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(4).find("window 90x90") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(5).find("window 1720x720") != std::string::npos);
}

TEST(view_distance_log_rate_cap_is_deterministic_and_preserves_camera_classes) {
  CameraFixture fixture;
  VisualFarLogClockGuard clock_guard;
  VisualFarLogSinkGuard log_sink_guard;
  const CameraFrame frame = {1200, {10.0f, 30.0f, 20.0f},
                             0.0f, 0.0f, 1.0f, 0.8f};
  auto render_frame = [&](unsigned requested_far, bool zoom, int32_t viewport_width,
                          int32_t viewport_height) {
    CameraFrame active_frame = frame;
    active_frame.requested_far = requested_far;
    fixture.frame = &active_frame;
    zcls::set_visual_far_request(requested_far);
    EXPECT(zcls::camera_set_position(&fixture.camera_node, active_frame.position[0],
        active_frame.position[1], active_frame.position[2]) == 0);
    EXPECT(zcls::camera_set_rotation(&fixture.camera_node, active_frame.pitch,
        active_frame.yaw, 0.0f) == 0);
    EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node,
        active_frame.horizontal_fov, active_frame.vertical_fov) == 0);
    fixture.window.put<int32_t>(8, viewport_width);
    fixture.window.put<int32_t>(12, viewport_height);
    if (zoom) {
      zcls::ScopedZoomVisualFar zoom_scope(&fixture.camera);
      EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    } else {
      EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
    }
  };

  // Unseen classes reserve two slots while main-camera states attempt to flood.
  render_frame(1200, false, 3440, 1440);
  for (int index = 0; index < 40; ++index)
    render_frame(index % 2 == 0 ? 1600 : 800, false, 3440, 1440);
  EXPECT(g_visual_far_log_lines.size() == 2);

  // Both new classes still get their first line, filling the four-line cap.
  render_frame(800, true, 90, 90);
  render_frame(800, false, 90, 90);
  EXPECT(g_visual_far_log_lines.size() == zcls::kVisualFarLogLinesPerSecond);
  EXPECT(g_visual_far_log_lines.at(0).find("camera main") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(2).find("camera zoom") != std::string::npos);
  EXPECT(g_visual_far_log_lines.at(3).find("camera other") != std::string::npos);

  // Four distinct main-camera states fit in one fresh window and all are logged.
  advance_visual_far_test_clock();
  const unsigned main_requests[] = {1200, 1600, 800, 1200};
  for (unsigned requested_far : main_requests)
    render_frame(requested_far, false, 3440, 1440);
  EXPECT(g_visual_far_log_lines.size() ==
         2 * zcls::kVisualFarLogLinesPerSecond);

  // Alternating states beyond the cap cannot add lines in the same window.
  for (int index = 0; index < 40; ++index)
    render_frame(index % 2 == 0 ? 1600 : 800, false, 3440, 1440);
  EXPECT(g_visual_far_log_lines.size() ==
         2 * zcls::kVisualFarLogLinesPerSecond);

  // At the rolling-window boundary, a new main-camera state is admitted again.
  advance_visual_far_test_clock();
  render_frame(1600, false, 3440, 1440);
  EXPECT(g_visual_far_log_lines.size() ==
         2 * zcls::kVisualFarLogLinesPerSecond + 1);
}

TEST(view_distance_virtual_tiler_usage_line_is_logged) {
  CameraFixture fixture;
  VisualFarLogSinkGuard log_sink_guard;
  const CameraFrame frame = {800, {0.0f, 30.0f, 0.0f}, 0.0f, 0.0f, 1.0f, 0.8f};
  fixture.frame = &frame;
  EXPECT(zcls::camera_set_position(&fixture.camera_node, 0.0f, 30.0f, 0.0f) == 0);
  EXPECT(zcls::camera_set_rotation(&fixture.camera_node, 0.0f, 0.0f, 0.0f) == 0);
  EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node, 1.0f, 0.8f) == 0);
  zcls::set_visual_far_request(800);
  EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  fixture.window.put<int32_t>(8, 90);
  fixture.window.put<int32_t>(12, 90);
  {
    zcls::ScopedZoomVisualFar zoom_scope(&fixture.camera);
    EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  }
  EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);

  fixture.world.put<int32_t>(0x50, 1);
  fixture.world.put<int32_t>(0x54, 5);
  fixture.world.put<int32_t>(0x58, 5);
  fixture.world.put<int32_t>(0x5c, 0);
  fixture.world.put<int32_t>(0x60, 0);
  fixture.world.put<float>(0x34, -2000.0f);
  fixture.world.put<float>(0x38, -2000.0f);
  fixture.world.put<float>(0x44, 2000.0f);
  fixture.world.put<float>(0x48, 2000.0f);
  fixture.world.put<float>(0x64, 4000.0f);
  fixture.world.put<float>(0x68, 4000.0f);
  fixture.world.put<float>(0x6c, -2000.0f);
  fixture.world.put<float>(0x70, -2000.0f);
  fixture.world.put<float>(0x74, 1.0f / 800.0f);
  fixture.world.put<float>(0x78, 1.0f / 800.0f);
  fixture.world.put<int32_t>(0x88, 5);
  fixture.world.put<int32_t>(0x8c, 5);
  for (int32_t row = 0; row < 5; ++row) {
    for (int32_t column = 0; column < 5; ++column) {
      auto& partition = fixture.partitions[row * 5 + column];
      partition.put<uint32_t>(4, 1);
      partition.put<float>(8, static_cast<float>(column * 800 + 400));
      partition.put<float>(0xc, static_cast<float>(row * 800 + 400));
    }
  }
  fixture.window.put<int32_t>(8, 3440);
  fixture.window.put<int32_t>(12, 1440);
  EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  EXPECT(std::any_of(g_visual_far_log_lines.begin(), g_visual_far_log_lines.end(),
      [](const std::string& line) {
        return line.find("mw3: virtual view cells: rings ") == 0 &&
               line.find("max cells per ring ") != std::string::npos;
      }));
}

TEST(view_distance_log_floats_tolerate_animation_and_nan) {
  CameraFixture fixture;
  VisualFarLogClockGuard clock_guard;
  VisualFarLogSinkGuard log_sink_guard;
  const zmod::Fog old_fog = zmod::fog();
  const CameraFrame frame = {800, {10.0f, 30.0f, 20.0f},
                             0.0f, 0.0f, 1.0f, 0.8f};
  zmod::fog_set_on(1);
  zmod::fog_set_linear(0);
  zmod::fog_set_far(700.0f);
  fixture.frame = &frame;
  EXPECT(zcls::camera_set_position(&fixture.camera_node, frame.position[0],
      frame.position[1], frame.position[2]) == 0);
  EXPECT(zcls::camera_set_rotation(&fixture.camera_node, frame.pitch,
      frame.yaw, 0.0f) == 0);
  EXPECT(zcls::camera_set_fov_angles(&fixture.camera_node,
      frame.horizontal_fov, frame.vertical_fov) == 0);
  zcls::set_visual_far_request(800);

  auto render_frame = [&]() {
    EXPECT(zcls::render_world(&fixture.camera_node, 0) == 0);
  };

  zmod::fog_set_near(300.0f);
  render_frame();
  zmod::fog_set_near(300.25f);
  render_frame();
  EXPECT(g_visual_far_log_lines.size() == 1);
  zmod::fog_set_near(300.75f);
  render_frame();
  EXPECT(g_visual_far_log_lines.size() == 2);
  const float not_a_number = std::numeric_limits<float>::quiet_NaN();
  advance_visual_far_test_clock();
  zmod::fog_set_near(not_a_number);
  render_frame();
  render_frame();
  EXPECT(g_visual_far_log_lines.size() == 3);

  zmod::fog() = old_fog;
}

namespace {
// What the draw table was given for one polygon, in screen space.
struct DrawnPolygon {
  std::vector<zmod::TLVertex> vertices;
};

// A beam in a world of 100-unit cells, made, filed, recorded and blended by the
// game's own code. It starts 490 units ahead of the camera, in a cell clear of
// the near plane and of the screen's edges, and points back at the camera two
// units under its eye line. Its length is its z scale, as in zwep_beam.
struct BeamFixture : CameraFixture {
  // Making the world pushes its fog settings to the shared ones.
  zmod::Fog old_fog = zmod::fog();
  zrndr::FogColor old_fog_color = zrndr::fog_color();
  zrndr::DeviceFog old_device_fog = zrndr::device_fog();
  zmod::DrawTable old_table = zmod::draw_table();
  zfix::Options old_options = zfix::options();
  zmod::Clip2D old_clip2d = zmod::clip2d();
  zmod::Clip3dBuffers old_clip3d = zmod::clip3d_buffers();
  float positions[4][3]{};
  uint32_t indices[4] = {0, 1, 2, 3};
  float uvs[8] = {0, 0, 1, 0, 1, 1, 0, 1};
  float colors[12]{};
  zmod::Material material{};
  zmod::Polygon polygon{};
  zmod::Model model{};
  zcls::Node* grid_world = zcls::world_create();
  zcls::Node* beam = zcls::object3d_create();
  std::vector<DrawnPolygon> drawn;

  BeamFixture() {
    zcls::interp::clear();
    zcls::world_render_hooks() = {};
    zmod::walk_state().draw = zmod::draw_model;
    zmod::draw_table() = {};
    zmod::DrawTable& table = zmod::draw_table();
    table.ctx = this;
    table.flat = [](void* ctx, uint32_t, int32_t, int32_t count, int32_t, int32_t) {
      static_cast<BeamFixture*>(ctx)->keep_drawn(count);
    };
    table.textured = [](void* ctx, int32_t count, void*, float, int32_t) {
      static_cast<BeamFixture*>(ctx)->keep_drawn(count);
    };

    // The world's z runs from 100 behind the camera to 500 ahead (-z).
    zcls::world_set_origin(grid_world, -50.0f, 100.0f);
    zcls::world_set_size(grid_world, 100.0f, -600.0f);
    zcls::world_make_grid(grid_world, 100.0f, -100.0f);
    camera.nodes[0] = grid_world;
    EXPECT(zcls::camera_set_fov_angles(&camera_node, 1.0f, 0.8f) == 0);

    material.alpha = 255;
    polygon.vertex_indices = indices;
    polygon.material = &material;
    polygon.uvs = uvs;
    polygon.colors = colors;
    model.vertices = &positions[0][0];
    model.polygons = &polygon;
    set_model_count(0x10, 1);  // polygons
    set_model_count(0x14, 4);  // vertices

    constexpr uint32_t kActiveNode = 4, kHasModelBox = 0x200, kInTheWorld = 0x80000;
    constexpr int kModelBoxOffset = 0x8c;
    const float model_box[6] = {-1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f};
    std::memcpy(beam->raw + kModelBoxOffset, model_box, sizeof model_box);
    beam->set_flags(beam->flags() | kActiveNode | kHasModelBox | kInTheWorld);
    beam->model = &model;
    zcls::world_add_child(grid_world, beam);
    zcls::object3d_set_translation(beam, 0.0f, -2.0f, -490.0f);
  }

  ~BeamFixture() {
    zcls::interp::clear();
    beam->model = nullptr;
    zcls::world_remove_child(grid_world, beam);
    zcls::node_destroy(beam);
    camera.nodes[0] = &world_node;
    zcls::node_destroy(grid_world);
    zmod::fog() = old_fog;
    zrndr::fog_color() = old_fog_color;
    zrndr::device_fog() = old_device_fog;
    zmod::draw_table() = old_table;
    zfix::options() = old_options;
    zmod::clip2d() = old_clip2d;
    zmod::clip3d_buffers() = old_clip3d;
  }

  void set_model_count(int offset, uint32_t value) {
    std::memcpy(model.header + offset, &value, sizeof value);
  }

  void keep_drawn(int32_t count) {
    const zmod::TLVertex* first = zmod::clip2d().tl;
    drawn.push_back({{first, first + count}});
  }

  void use_polygon(bool textured, bool strip) {
    constexpr float kSheet[4][3] = {{-1, 0, 0}, {1, 0, 0}, {1, 0, 1}, {-1, 0, 1}};
    // A strip zigzags over the same four corners. It is wound to face up at the
    // camera: a strip that is cut drops its triangles that face away.
    constexpr int kFanOrder[4] = {0, 1, 2, 3};
    constexpr int kStripOrder[4] = {1, 0, 2, 3};
    const int* order = strip ? kStripOrder : kFanOrder;
    for (int i = 0; i < 4; ++i) std::memcpy(positions[i], kSheet[order[i]], sizeof positions[i]);
    constexpr uint32_t kStrip = 1u << 10, kTwoSided = 0x100;
    polygon.flags = 4 | (strip ? kStrip : kTwoSided);
    material.flags = textured ? 1 : 0;
  }

  // One simulation step that leaves the beam this long.
  void step(float length) {
    zcls::object3d_set_scale(beam, 1.0f, 1.0f, length);
    zcls::interp::settle_world_caches();
    zcls::interp::record();
  }

  // A frame drawn `alpha` of the way from the last step but one to the last.
  void draw(float alpha) {
    drawn.clear();
    zcls::interp::apply(alpha);
    EXPECT(zcls::render_world(&camera_node, 0) == 0);
    zcls::interp::restore();
  }

  bool filed_in_a_cell() const {
    constexpr int kCellColumnOffset = 0x4c;
    return beam->get<int32_t>(kCellColumnOffset) >= 0;
  }

  // sz is near / distance: 0 to 1 for everything beyond the near plane.
  bool every_depth_is_valid() const {
    for (const DrawnPolygon& one : drawn)
      for (const zmod::TLVertex& vertex : one.vertices)
        if (!(vertex.sz > 0.0f && vertex.sz <= 1.0001f)) return false;
    return true;
  }

  // The game's screen edges lie half a pixel outside the window.
  bool every_corner_is_on_screen() const {
    constexpr float kEdge = 0.5f;
    const float width = static_cast<float>(window.get<int32_t>(8));
    const float height = static_cast<float>(window.get<int32_t>(12));
    for (const DrawnPolygon& one : drawn)
      for (const zmod::TLVertex& vertex : one.vertices)
        if (!(vertex.sx >= -kEdge && vertex.sx <= width + kEdge && vertex.sy >= -kEdge &&
              vertex.sy <= height + kEdge))
          return false;
    return true;
  }
};
}  // namespace

// Issue 859: a beam that suddenly gets shorter (it swept onto something nearer)
// is filed in a cell by its new length, but drawn between the two steps partly
// at the old one. A cell wholly ahead of the camera has no near plane to cut
// at, so the part still reaching behind the camera came out mirrored, with a
// negative depth.
TEST(shortened_beam_is_cut_at_the_near_plane_between_steps) {
  constexpr float kPastTheCamera = 750.0f, kShort = 60.0f, kShorter = 50.0f;
  constexpr float kEarlyInTheStep = 0.25f;  // still about 580 long: past the camera
  struct Case {
    bool textured, strip;
  };
  constexpr Case cases[] = {{false, false}, {true, false}, {true, true}};
  for (const Case& beam_case : cases) {
    BeamFixture fixture;
    fixture.use_polygon(beam_case.textured, beam_case.strip);

    // Drawn where the step left it, the long beam is in no cell and is cut by
    // the original's own rules: only the drawing between steps needs the fix.
    zfix::options().fixed = false;
    fixture.step(kPastTheCamera);
    EXPECT(!fixture.filed_in_a_cell());
    fixture.draw(1.0f);
    EXPECT(!fixture.drawn.empty() && fixture.every_depth_is_valid());

    fixture.step(kShort);
    EXPECT(fixture.filed_in_a_cell());
    fixture.draw(kEarlyInTheStep);
    EXPECT(!fixture.drawn.empty() && !fixture.every_depth_is_valid());
    zfix::options().fixed = true;
    fixture.draw(kEarlyInTheStep);
    EXPECT(!fixture.drawn.empty() && fixture.every_depth_is_valid());
    // The near end of the cut lies below the view, so the edges cut it too.
    EXPECT(fixture.every_corner_is_on_screen());
    // Only that polygon's planes changed, not those the walk gave the model.
    constexpr uint32_t kNearPlane = 0x10;
    EXPECT(!(zmod::draw_state().clip.mask & kNearPlane));

    // Wholly ahead of the camera, it is drawn the same with and without the fix.
    fixture.step(kShorter);
    zfix::options().fixed = false;
    fixture.draw(kEarlyInTheStep);
    const std::vector<DrawnPolygon> original = fixture.drawn;
    zfix::options().fixed = true;
    fixture.draw(kEarlyInTheStep);
    EXPECT(!original.empty());
    EXPECT(fixture.drawn.size() == original.size());
    for (std::size_t i = 0; i < std::min(fixture.drawn.size(), original.size()); ++i) {
      const auto& now = fixture.drawn[i].vertices;
      const auto& before = original[i].vertices;
      EXPECT(now.size() == before.size());
      for (std::size_t k = 0; k < std::min(now.size(), before.size()); ++k)
        EXPECT(now[k].sx == before[k].sx && now[k].sy == before[k].sy && now[k].sz == before[k].sz);
    }
  }
}
