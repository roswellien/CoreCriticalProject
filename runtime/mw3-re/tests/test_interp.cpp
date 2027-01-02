#include <array>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "check.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_di.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/cls_world.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zclass/window.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zrender/zrndr_fog.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app.h"
#include "mech3/app_states.h"
#include "mech3/fixed_step.h"
#include "gamez/zutil/ztimer.h"
#include "frontend/core_critical/renderer/temporal_math.hpp"

// #485 (docs/fixed-step.md): frames drawn between simulation steps blend each
// moved node, and the simulation only ever sees the exact transforms.

namespace {
bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// Package builds never opt into host camera-cut diagnostics.
#ifdef MW3_PACKAGE_BUILD
constexpr bool kCameraHistoryAvailable = false;
#else
constexpr bool kCameraHistoryAvailable = true;
#endif

// A turn of `degrees` about the up axis, at `x` along the ground.
void yaw_at(float degrees, float x, float m[12]) {
  const float r = degrees * 3.14159265f / 180.0f;
  const float c = std::cos(r), s = std::sin(r);
  const float rows[12] = {c, 0, -s, 0, 1, 0, s, 0, c, x, 0, 0};
  for (int i = 0; i < 12; ++i) m[i] = rows[i];
}

float* local_of(zcls::Node* node) { return static_cast<zcls::Object3d*>(node->data)->floats(0x30); }

struct CameraHistoryEnableScope {
  bool previous;
  explicit CameraHistoryEnableScope(bool enabled)
      : previous(zcls::interp::camera_history_enabled()) {
    zcls::interp::set_camera_history_enabled(enabled);
  }
  ~CameraHistoryEnableScope() { zcls::interp::set_camera_history_enabled(previous); }
  CameraHistoryEnableScope(const CameraHistoryEnableScope&) = delete;
  CameraHistoryEnableScope& operator=(const CameraHistoryEnableScope&) = delete;
};
}  // namespace

TEST(interp_blend_matrix_ends_and_middle) {
  float from[12], to[12], out[12];
  yaw_at(0, 0, from);
  yaw_at(90, 10, to);
  zcls::interp::blend_matrix(from, to, 0.0f, out);
  for (int i = 0; i < 12; ++i) EXPECT(near(out[i], from[i]));
  zcls::interp::blend_matrix(from, to, 1.0f, out);
  for (int i = 0; i < 12; ++i) EXPECT(near(out[i], to[i]));
  zcls::interp::blend_matrix(from, to, 0.5f, out);
  float half[12];
  yaw_at(45, 5, half);
  for (int i = 0; i < 12; ++i) EXPECT(near(out[i], half[i]));
}

TEST(interp_blend_matrix_keeps_scale) {
  float from[12], to[12], out[12];
  yaw_at(0, 0, from);
  yaw_at(30, 0, to);
  for (int i = 0; i < 3; ++i) from[i] *= 2.0f, to[i] *= 4.0f;  // the right axis scaled 2, then 4
  zcls::interp::blend_matrix(from, to, 0.5f, out);
  EXPECT(near(std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]), 3.0f));
  EXPECT(near(std::sqrt(out[3] * out[3] + out[4] * out[4] + out[5] * out[5]), 1.0f));
}

// Ours (#485): a node scaled to nothing on an axis at either end (hidden, or
// grown from 0 by an effect animation) has no rotation to blend: it is drawn
// with the newer rows, its position still blended, and never with a bogus
// rotation or a NaN.
TEST(interp_blend_matrix_a_flattened_row_takes_the_newer_rows) {
  float from[12], to[12], out[12];
  yaw_at(0, 0, from);
  yaw_at(30, 2, to);
  for (int i = 0; i < 3; ++i) from[i] = 0.0f;  // the right axis scaled to 0 at the start
  zcls::interp::blend_matrix(from, to, 0.5f, out);
  bool rows_are_newer = true;
  for (int c = 0; c < 9; ++c) rows_are_newer = rows_are_newer && out[c] == to[c];
  EXPECT(rows_are_newer);
  EXPECT(near(out[9], 0.5f * (from[9] + to[9])) && near(out[11], 0.5f * (from[11] + to[11])));
  yaw_at(0, 0, from);
  for (int c = 3; c < 6; ++c) to[c] = std::nanf("");  // the newer up axis not a number
  zcls::interp::blend_matrix(from, to, 0.5f, out);
  bool same_as_newer = true;
  for (int c = 0; c < 9; ++c) same_as_newer = same_as_newer && (out[c] == to[c] || (std::isnan(out[c]) && std::isnan(to[c])));
  EXPECT(same_as_newer);
}

TEST(interp_apply_blends_restore_gives_back_the_exact_matrix) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  float m[12];
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  yaw_at(0, 2, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  zcls::interp::apply(0.25f);
  EXPECT(near(local_of(node)[9], 0.5f));
  zcls::interp::restore();
  EXPECT(local_of(node)[9] == 2.0f);
  zcls::interp::clear();
}

// #954: a weapon's beam keeps its segment nodes between shots and only hides
// them, so a segment shown again starts from the last shot's transform. The
// step that shows it again is a cut: drawn where it is, not swept in from
// where it was hidden. A node that stays shown still blends.
TEST(interp_a_node_shown_again_is_drawn_where_it_is) {
  constexpr uint32_t kActive = 4;
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  float m[12];
  // The last shot ends at x 0 and the beam is hidden there.
  node->set_flags(node->flags() & ~kActive);
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  // The next shot shows it again at x 10.
  yaw_at(0, 10, m);
  zcls::object3d_set_matrix(node, m);
  node->set_flags(node->flags() | kActive);
  zcls::interp::record();
  zcls::interp::apply(0.25f);
  EXPECT(local_of(node)[9] == 10.0f);
  zcls::interp::restore();
  // Still shown on the next step: it moves to x 12 and blends again.
  yaw_at(0, 12, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  zcls::interp::apply(0.25f);
  EXPECT(near(local_of(node)[9], 10.5f));
  zcls::interp::restore();
  EXPECT(local_of(node)[9] == 12.0f);
  zcls::interp::clear();
}

// #954: what a beam draws is its FLYOUT model, a child of the segment node,
// and only the segment is hidden and shown. A child in the world tree keeps a
// cached world matrix, which the draw uses as it is, so the child of a node
// shown again is drawn where it is too, not swept in from the last shot.
TEST(interp_the_child_of_a_node_shown_again_is_drawn_where_it_is) {
  constexpr uint32_t kActive = 4;
  zcls::interp::clear();
  zcls::Node* segment = zcls::object3d_create();
  zcls::Node* model = zcls::object3d_create();
  EXPECT(segment != nullptr && model != nullptr);
  if (!segment || !model) return;
  zcls::node_link(segment, model);
  zcls::node_set_tree_valid(segment, 1);
  zcls::object3d_set_translation(model, 0.0f, 0.0f, 1.0f);
  auto* model_data = static_cast<zcls::Object3d*>(model->data);
  // The last shot ends at x 0 and the segment is hidden there.
  segment->set_flags(segment->flags() & ~kActive);
  zcls::object3d_set_translation(segment, 0.0f, 0.0f, 0.0f);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  // The next shot shows it again at x 10.
  zcls::object3d_set_translation(segment, 10.0f, 0.0f, 0.0f);
  segment->set_flags(segment->flags() | kActive);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  EXPECT((model_data->get<uint32_t>(0) & 0x20) == 0);
  zcls::interp::apply(0.25f);
  EXPECT(model_data->floats(0x60)[9] == 10.0f);
  zcls::interp::restore();
  // Still shown on the next step: the model follows the segment and blends.
  zcls::object3d_set_translation(segment, 12.0f, 0.0f, 0.0f);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  zcls::interp::apply(0.25f);
  EXPECT(near(model_data->floats(0x60)[9], 10.5f));
  zcls::interp::restore();
  zcls::interp::clear();
  zcls::node_unlink(segment, model);
  zcls::node_delete(model);
  zcls::node_delete(segment);
}

TEST(interp_child_leaving_hidden_parent_starts_at_current) {
  constexpr uint32_t kActive = 4;
  zcls::interp::clear();
  zcls::Node* segment = zcls::object3d_create();
  zcls::Node* model = zcls::object3d_create();
  EXPECT(segment != nullptr && model != nullptr);
  if (!segment || !model) return;
  zcls::node_link(segment, model);
  zcls::node_set_tree_valid(segment, 1);
  zcls::object3d_set_translation(model, 0.0f, 0.0f, 1.0f);
  auto* model_data = static_cast<zcls::Object3d*>(model->data);
  segment->set_flags(segment->flags() & ~kActive);
  zcls::object3d_set_translation(segment, 0.0f, 0.0f, 0.0f);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  zcls::Node* other = zcls::object3d_create();
  EXPECT(other != nullptr);
  if (!other) return;
  EXPECT(zcls::node_unlink(segment, model) == 0);
  EXPECT(zcls::node_link(other, model) == 0);
  zcls::node_set_tree_valid(other, 1);
  zcls::object3d_set_translation(other, 10.0f, 0.0f, 0.0f);
  zcls::object3d_set_translation(segment, 10.0f, 0.0f, 0.0f);
  segment->set_flags(segment->flags() | kActive);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  EXPECT((model_data->get<uint32_t>(0) & 0x20) == 0);
  EXPECT(model_data->floats(0x60)[9] == 10.0f);
  zcls::interp::apply(0.25f);
  EXPECT(model_data->floats(0x60)[9] == 10.0f);
  zcls::interp::restore();
  EXPECT(model_data->floats(0x60)[9] == 10.0f);
  zcls::object3d_set_translation(other, 12.0f, 0.0f, 0.0f);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  zcls::interp::apply(0.25f);
  EXPECT(near(model_data->floats(0x60)[9], 10.5f));
  zcls::interp::restore();
  zcls::interp::clear();
  zcls::node_unlink(other, model);
  zcls::node_delete(other);
  zcls::node_delete(model);
  zcls::node_delete(segment);
}

// A node update during the draw builds the local matrix from the angles and
// clears that flag (1); the stale flag (0x20) may change too. Restore gives
// back the whole data flags word as the draw found it, with the local.
TEST(interp_restore_gives_back_the_whole_flags_word) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  auto* data = static_cast<zcls::Object3d*>(node->data);
  float m[12];
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  yaw_at(0, 2, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  data->put<uint32_t>(0, data->get<uint32_t>(0) | 1u);
  const uint32_t before = data->get<uint32_t>(0);
  zcls::interp::apply(0.5f);
  data->put<uint32_t>(0, (data->get<uint32_t>(0) & ~1u) ^ 0x20u);  // what a node update in the draw does
  zcls::interp::restore();
  EXPECT(data->get<uint32_t>(0) == before);
  EXPECT(local_of(node)[9] == 2.0f);
  zcls::interp::clear();
}

// A move marks a node and its children changed (0x2000000), skipping a child
// that still has the mark; the renderers clear it on what they walk. With the
// fixed step the draws' clearing never stays (two steps may run with no draw
// between them, below 30 fps): restore gives the marks back, and each step's
// settle_world_caches clears them on the active nodes in the world tree, so the
// next step's move marks the child again.
TEST(interp_changed_marks_are_cleared_by_the_step_not_the_draw) {
  constexpr uint32_t kMark = 0x2000000, kActive = 4, kInWorldTree = 0x80000;
  zcls::interp::clear();
  zcls::Node* parent = zcls::object3d_create();
  zcls::Node* child = zcls::object3d_create();
  EXPECT(parent != nullptr && child != nullptr);
  if (!parent || !child) return;
  zcls::node_add_child(parent, child);
  for (zcls::Node* n : {parent, child}) n->set_flags((n->flags() | kActive | kInWorldTree) & ~kMark);
  zcls::node_mark_unk25(parent);
  EXPECT((parent->flags() & kMark) && (child->flags() & kMark));
  zcls::interp::record();
  zcls::interp::apply(0.5f);
  for (zcls::Node* n : {parent, child}) n->set_flags(n->flags() & ~kMark);  // what the renderers do
  zcls::interp::restore();
  EXPECT((parent->flags() & kMark) && (child->flags() & kMark));
  zcls::interp::settle_world_caches();
  EXPECT(!(parent->flags() & kMark) && !(child->flags() & kMark));
  // The child's world cache brought up to date, then the parent moves again.
  static_cast<zcls::Object3d*>(child->data)->put<uint32_t>(0, 0);
  zcls::node_mark_unk25(parent);
  EXPECT((child->flags() & kMark) && (static_cast<zcls::Object3d*>(child->data)->get<uint32_t>(0) & 0x20));
  zcls::interp::clear();
}

namespace {
zcls::Node* g_zoom_camera = nullptr;
bool g_zoom_shows = true;
int g_zoom_placed = 0;
float g_zoom_x = 1.0f;  // where the next step places the zoom camera
zcls::Node* zoom_camera() { return g_zoom_camera; }
bool place_zoom_camera() {
  if (!g_zoom_shows) return false;
  ++g_zoom_placed;
  zcls::camera_set_position(g_zoom_camera, g_zoom_x, 2.0f, 3.0f);
  return true;
}
float camera_x(zcls::Node* camera) {
  return static_cast<zcls::Camera*>(camera->data)->get<float>(0x14);
}
}  // namespace

// The reticle's zoom window camera is placed in each step through the step
// camera (interp::set_step_camera), so a draw's own placing of it never stays,
// the first draw that shows it included; another camera a draw moves (a debug
// or HUD view) keeps its new place. A return from the pause menu (clear(true))
// keeps the cameras the last frame drew.
TEST(interp_a_step_placed_camera_never_keeps_a_draws_place) {
  zcls::interp::clear();
  zcls::Node* zoom = zcls::camera_create();
  zcls::Node* other = zcls::camera_create();
  EXPECT(zoom != nullptr && other != nullptr);
  if (!zoom || !other) return;
  g_zoom_camera = zoom;
  g_zoom_shows = true;
  g_zoom_placed = 0;
  zcls::interp::set_step_camera({&zoom_camera, &place_zoom_camera});
  // The window opens: no step has placed its camera yet, and the first draw
  // that shows it places it from the blended view. That place never stays.
  zcls::camera_set_position(zoom, 5.0f, 5.0f, 5.0f);
  zcls::interp::record();
  zcls::interp::apply(0.5f);
  zcls::camera_set_position(zoom, 9.0f, 9.0f, 9.0f);
  zcls::rendered_cameras().push_back(other);  // what render_world does for each camera it draws
  zcls::rendered_cameras().push_back(zoom);
  zcls::interp::restore();
  EXPECT(camera_x(zoom) == 5.0f);
  zcls::interp::prepare_cameras();
  EXPECT(g_zoom_placed == 1 && camera_x(zoom) == 1.0f);
  zcls::interp::record();
  zcls::interp::apply(0.5f);
  zcls::camera_set_position(zoom, 9.0f, 9.0f, 9.0f);  // the draw places both again
  zcls::camera_set_position(other, 7.0f, 7.0f, 7.0f);
  zcls::rendered_cameras().push_back(zoom);
  zcls::rendered_cameras().push_back(other);
  zcls::interp::restore();
  EXPECT(camera_x(zoom) == 1.0f);
  EXPECT(camera_x(other) == 7.0f);
  zcls::interp::clear(true);
  zcls::interp::prepare_cameras();
  EXPECT(g_zoom_placed == 2);
  // Once no draw would show it, the steps leave it, drawn last frame or not.
  g_zoom_shows = false;
  zcls::camera_set_position(zoom, 4.0f, 4.0f, 4.0f);
  zcls::interp::prepare_cameras();
  EXPECT(g_zoom_placed == 2 && camera_x(zoom) == 4.0f);
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(zoom);
  zcls::node_destroy(other);
}

// One step of the zoom window's camera, as run_fixed_steps does it: placed by
// prepare_cameras, then recorded.
static void zoom_step(float x) {
  g_zoom_x = x;
  zcls::interp::prepare_cameras();
  zcls::interp::record();
}

// The zoom window's camera is drawn between steps at the blend of its last two
// step poses, as the player's is, and the step's exact pose is back after the
// draw (#715). The window's own draw doesn't place it while drawing between
// steps (HudZoomWindow::place_camera), so the blend stands for the whole draw.
TEST(interp_the_step_camera_is_drawn_at_its_blend) {
  zcls::interp::clear();
  zcls::Node* zoom = zcls::camera_create();
  EXPECT(zoom != nullptr);
  if (!zoom) return;
  g_zoom_camera = zoom;
  g_zoom_shows = true;
  zcls::interp::set_step_camera({&zoom_camera, &place_zoom_camera});
  zoom_step(1.0f);
  zoom_step(3.0f);
  zcls::interp::apply(0.5f);
  EXPECT(camera_x(zoom) == 2.0f);
  zcls::interp::restore();
  EXPECT(camera_x(zoom) == 3.0f);
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(zoom);
}

// While the zoom window is shut its camera keeps an old pose, which the steps
// still record; the first step that places it again is a cut, so the first draw
// after the window opens shows the new pose, not a swing from the old one.
TEST(interp_the_step_camera_is_not_blended_from_before_the_window_opened) {
  zcls::interp::clear();
  zcls::Node* zoom = zcls::camera_create();
  EXPECT(zoom != nullptr);
  if (!zoom) return;
  g_zoom_camera = zoom;
  zcls::interp::set_step_camera({&zoom_camera, &place_zoom_camera});
  g_zoom_shows = false;
  zcls::camera_set_position(zoom, 4.0f, 2.0f, 3.0f);
  zoom_step(4.0f);
  zoom_step(4.0f);
  g_zoom_shows = true;
  zoom_step(1.0f);
  zcls::interp::apply(0.5f);
  EXPECT(camera_x(zoom) == 1.0f);
  zcls::interp::restore();
  zoom_step(3.0f);  // the next step blends again
  zcls::interp::apply(0.5f);
  EXPECT(camera_x(zoom) == 2.0f);
  zcls::interp::restore();
  {
    CameraHistoryEnableScope enable_camera_history(true);
    const auto before_reopen = zcls::interp::camera_history_epoch(zoom);
    g_zoom_shows = false;
    zoom_step(3.0f);
    g_zoom_shows = true;
    zoom_step(3.1f);
    // There was no closed-window draw to remove the previous zoom snapshot.
    if (kCameraHistoryAvailable) {
      EXPECT(zcls::interp::camera_history_epoch(zoom) > before_reopen);
    } else {
      EXPECT(zcls::interp::camera_history_epoch(zoom) == before_reopen);
    }
  }
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(zoom);
}

// The view moved to another mech whose zoom window is open: its zoom camera is
// another camera, last recorded at an old pose, so its first placed step is a
// cut too, not a swing from that old pose.
TEST(interp_a_new_step_camera_is_not_blended_from_its_old_pose) {
  zcls::interp::clear();
  zcls::Node* first = zcls::camera_create();
  zcls::Node* second = zcls::camera_create();
  EXPECT(first != nullptr && second != nullptr);
  if (!first || !second) return;
  g_zoom_shows = true;
  zcls::interp::set_step_camera({&zoom_camera, &place_zoom_camera});
  zcls::camera_set_position(second, 4.0f, 2.0f, 3.0f);  // the other mech's zoom, left where it was
  g_zoom_camera = first;
  zoom_step(1.0f);
  zoom_step(1.0f);
  g_zoom_camera = second;  // the view moves to the other mech
  zoom_step(1.0f);
  zcls::interp::apply(0.5f);
  EXPECT(camera_x(second) == 1.0f);
  zcls::interp::restore();
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(first);
  zcls::node_destroy(second);
}

namespace {
// The camera camera_prepare last worked on when the zoom camera was placed.
const void* g_prepared_before_zoom = nullptr;
bool place_zoom_camera_noting_order() {
  g_prepared_before_zoom = zcls::scene_walk().camera;
  return place_zoom_camera();
}
// A camera a draw would draw (camera_would_draw): a window with an area and a
// world. Returns the two nodes to destroy after.
struct DrawableParts {
  zcls::Node* window;
  zcls::Node* world;
};
DrawableParts make_drawable(zcls::Node* camera) {
  DrawableParts parts{zcls::window_create(), zcls::world_create()};
  zcls::camera_set_window(camera, parts.window);
  zcls::camera_set_world(camera, parts.world);
  return parts;
}
}  // namespace

// Before a mission's first draw there is no drawn set to follow, so the steps
// prepare the cameras on the cameras' list a draw would draw, with the zoom
// camera second: after the first (the player view's), as the draw draws them
// (#703). Pinned so a change to that order shows up here.
TEST(interp_before_the_first_draw_the_step_camera_is_prepared_second) {
  zcls::interp::clear();
  zcls::Node* zoom = zcls::camera_create();
  zcls::Node* other = zcls::camera_create();
  EXPECT(zoom != nullptr && other != nullptr);
  if (!zoom || !other) return;
  const DrawableParts parts = make_drawable(other);
  g_zoom_camera = zoom;
  g_zoom_shows = true;
  g_prepared_before_zoom = nullptr;
  zcls::scene_walk().camera = nullptr;
  zcls::interp::set_step_camera({&zoom_camera, &place_zoom_camera_noting_order});
  zcls::interp::prepare_cameras();
  EXPECT(g_prepared_before_zoom == other->data);
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(zoom);
  zcls::node_destroy(other);
  zcls::node_destroy(parts.window);
  zcls::node_destroy(parts.world);
}

// A return from the pause menu (clear(true)) keeps the cameras the last frame
// drew, so the next step prepares them in that frame's order; a mission start
// (clear()) forgets them, and the steps fall back to the cameras' list with the
// zoom camera second (#703). The drawn frame here drew the zoom camera first,
// which the fallback never does, so the two cases can't pass for each other.
TEST(interp_clear_true_keeps_the_drawn_cameras_clear_forgets_them) {
  zcls::interp::clear();
  zcls::Node* zoom = zcls::camera_create();
  zcls::Node* other = zcls::camera_create();
  EXPECT(zoom != nullptr && other != nullptr);
  if (!zoom || !other) return;
  const DrawableParts parts = make_drawable(other);
  g_zoom_camera = zoom;
  g_zoom_shows = true;
  zcls::interp::set_step_camera({&zoom_camera, &place_zoom_camera_noting_order});
  auto draw_zoom_first = [&] {
    zcls::interp::record();
    zcls::interp::apply(0.5f);
    zcls::rendered_cameras().push_back(zoom);
    zcls::rendered_cameras().push_back(other);
    zcls::interp::restore();
  };
  auto prepared_before_zoom = [&] {
    zcls::scene_walk().camera = nullptr;
    g_prepared_before_zoom = &g_prepared_before_zoom;  // not a camera: set by the placer
    zcls::interp::prepare_cameras();
    return g_prepared_before_zoom;
  };
  draw_zoom_first();
  zcls::interp::clear(true);
  EXPECT(prepared_before_zoom() == nullptr);  // kept: the zoom camera first
  draw_zoom_first();
  zcls::interp::clear();
  EXPECT(prepared_before_zoom() == other->data);  // forgotten: the cameras' list, the zoom second
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(zoom);
  zcls::node_destroy(other);
  zcls::node_destroy(parts.window);
  zcls::node_destroy(parts.world);
}

// A step camera named with no placer (#703) is never placed, so the steps
// never prepare it, and preparing the others doesn't call through null.
TEST(interp_a_step_camera_without_a_placer_is_left_alone) {
  zcls::interp::clear();
  zcls::Node* zoom = zcls::camera_create();
  EXPECT(zoom != nullptr);
  if (!zoom) return;
  g_zoom_camera = zoom;
  g_zoom_placed = 0;
  zcls::interp::set_step_camera({&zoom_camera, nullptr});
  zcls::camera_set_position(zoom, 4.0f, 4.0f, 4.0f);
  zcls::interp::prepare_cameras();
  EXPECT(g_zoom_placed == 0 && camera_x(zoom) == 4.0f);
  zcls::interp::set_step_camera({});
  zcls::interp::clear();
  zcls::node_destroy(zoom);
}

TEST(interp_parented_camera_blend_preserves_child_flags_and_world_cache) {
  constexpr uint32_t kWorldStale = 0x20, kMark = 0x2000000;
  zcls::interp::clear();
  zcls::Node* parent = zcls::object3d_create();
  zcls::Node* child = zcls::object3d_create();
  // List 6 prepends, so the camera is visited before the child it marks.
  zcls::Node* camera = zcls::camera_create();
  EXPECT(parent != nullptr && child != nullptr && camera != nullptr);
  if (!parent || !child || !camera) return;
  zcls::node_link(parent, camera);
  zcls::node_link(camera, child);
  zcls::node_set_tree_valid(parent, 1);
  zcls::object3d_set_translation(child, 2.0f, 0.0f, 0.0f);

  zcls::camera_set_position(camera, 0.0f, 0.0f, 0.0f);
  zcls::interp::settle_world_caches();
  zcls::interp::record();
  zcls::camera_set_position(camera, 8.0f, 0.0f, 0.0f);
  zcls::interp::settle_world_caches();
  zcls::interp::record();

  auto* child_data = static_cast<zcls::Object3d*>(child->data);
  const uint32_t flags_before = child_data->get<uint32_t>(0);
  float world_before[12];
  std::memcpy(world_before, child_data->floats(0x60), sizeof world_before);
  EXPECT((flags_before & kWorldStale) == 0);
  EXPECT((child->flags() & kMark) == 0);
  EXPECT(near(world_before[9], 10.0f));

  zcls::interp::apply(0.5f);
  EXPECT(near(camera_x(camera), 4.0f));
  EXPECT((child->flags() & kMark) != 0);
  EXPECT((child_data->get<uint32_t>(0) & kWorldStale) != 0);
  float world_position[3];
  EXPECT(zcls::node_world_position(child, world_position) == 0);
  EXPECT(near(world_position[0], 6.0f));
  zcls::interp::restore();
  EXPECT(child_data->get<uint32_t>(0) == flags_before);
  EXPECT((child->flags() & kMark) == 0);
  EXPECT(std::memcmp(child_data->floats(0x60), world_before, sizeof world_before) == 0);

  zcls::camera_set_position(camera, 12.0f, 0.0f, 0.0f);
  EXPECT((child_data->get<uint32_t>(0) & kWorldStale) != 0);
  zcls::interp::settle_world_caches();
  EXPECT((child_data->get<uint32_t>(0) & kWorldStale) == 0);
  EXPECT(near(child_data->floats(0x60)[9], 14.0f));
  zcls::interp::clear();
  zcls::node_unlink(camera, child);
  zcls::node_unlink(parent, camera);
  zcls::node_delete(child);
  zcls::node_delete(camera);
  zcls::node_delete(parent);
}

TEST(interp_skips_unpurged_list_items) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  zcls::ListItem* item = zcls::list_head(zcls::kAllNodes);
  // Settling updates changed nodes, which would otherwise purge list 6.
  const int32_t purge_enabled = zcls::lists().enabled;
  zcls::lists().enabled = 0;
  zcls::list_remove(zcls::kAllNodes, node);
  EXPECT(item && item->node == nullptr);
  zcls::interp::settle_world_caches();
  zcls::interp::apply(0.5f);
  zcls::interp::restore();
  EXPECT(zcls::list_head(zcls::kAllNodes) == item);
  zcls::lists().enabled = purge_enabled;
  zcls::interp::clear();
  zcls::node_delete(node);
}

// Ours (#823): the cockpit follows the camera again after the world pass,
// marking the horizon subtree without walking it. Restore must undo those
// marks so the next draw or step can invalidate its restored clean caches.
TEST(interp_horizon_child_never_keeps_a_cache_from_another_camera_place) {
  constexpr uint32_t kWorldStale = 0x20, kMark = 0x2000000;
  for (int follower_slot : {2, 3}) {
    // The real chain is horizon -> sky -> sunpoly. Also cover a group node
    // and an inactive Object3d between the follower and its cached descendant.
    for (int sky_kind : {0, 1, 2}) {
      for (int draw_count : {1, 2}) {
        zcls::interp::clear();
        zcls::Node* camera = zcls::camera_create();
        zcls::Node* horizon = zcls::object3d_create();
        zcls::Node* sky = sky_kind == 1 ? zcls::node_alloc() : zcls::object3d_create();
        zcls::Node* sun = zcls::object3d_create();
        EXPECT(camera != nullptr && horizon != nullptr && sky != nullptr && sun != nullptr);
        if (!camera || !horizon || !sky || !sun) return;
        if (sky_kind == 1) sky->put<int32_t>(0x34, 6);
        zcls::node_link(horizon, sky);
        zcls::node_link(sky, sun);
        for (zcls::Node* node : {horizon, sky, sun})
          node->set_flags(node->flags() | 0x80004u);
        if (sky_kind == 2) sky->set_flags(sky->flags() & ~4u);
        auto* camera_data = static_cast<zcls::Camera*>(camera->data);
        auto* horizon_data = static_cast<zcls::Object3d*>(horizon->data);
        auto* sun_data = static_cast<zcls::Object3d*>(sun->data);
        camera_data->nodes[follower_slot] = horizon;
        zcls::camera_set_rotation(camera, 0.0f, 0.0f, 0.0f);
        zcls::object3d_set_translation(horizon, -20.0f, 7.0f, 0.0f);
        if (sky_kind != 1) zcls::object3d_set_translation(sky, 4.0f, 5.0f, 0.0f);
        zcls::object3d_set_translation(sun, 2.0f, 3.0f, -10.0f);
        zcls::interp::settle_world_caches();
        const float sky_x = sky_kind == 1 ? 0.0f : 4.0f;
        const float sky_y = sky_kind == 1 ? 0.0f : 5.0f;
        EXPECT(near(sun_data->floats(0x60)[9], -18.0f + sky_x));
        const uint32_t horizon_flags = horizon_data->get<uint32_t>(0);
        const uint32_t sun_flags = sun_data->get<uint32_t>(0);

        // Only the camera moves in these records; the subtree's clean world
        // caches stay at the previous camera place until horizon_follow.
        zcls::camera_set_position(camera, 0.0f, 8.0f, 0.0f);
        zcls::interp::record();
        zcls::camera_set_position(camera, 40.0f, 8.0f, 0.0f);
        zcls::interp::record();
        zcls::Camera* saved_camera = zcls::scene_walk().camera;
        zcls::scene_walk().camera = camera_data;
        zmth::Mat34 scratch;
        zmth::push(&scratch);
        for (int draw = 0; draw < draw_count; ++draw) {
          const float alpha = draw == 0 ? 0.25f : 0.75f;
          zcls::interp::apply(alpha);
          EXPECT(zcls::camera_matrices(camera, camera_data, nullptr) == 0);
          zcls::horizon_follow();
          zcls::update_changed();
          zmth::load_identity();
          EXPECT(zcls::node_to_world(sun, 1) == 0);
          EXPECT(near(sun_data->floats(0x60)[9], 40.0f * alpha + sky_x + 2.0f));
          EXPECT(near(sun_data->floats(0x60)[10],
                      (follower_slot == 2 ? 8.0f : 7.0f) + sky_y + 3.0f));
          EXPECT(near(sun_data->floats(0x60)[11], -10.0f));
          // The cockpit render_subtree follows again without walking the sky.
          zcls::horizon_follow();
          EXPECT((sun->flags() & kMark) != 0);
          zcls::interp::restore();
          EXPECT(near(camera_data->get<float>(0x14), 40.0f));
          EXPECT(near(horizon_data->floats(0x30)[9], -20.0f));
          EXPECT(horizon_data->get<uint32_t>(0) == horizon_flags);
          EXPECT(sun_data->get<uint32_t>(0) == sun_flags);
          EXPECT((sun->flags() & kMark) == 0);
          EXPECT(near(sun_data->floats(0x60)[9], -18.0f + sky_x));
        }
        // Exercise the next step both immediately after one draw and after
        // two consecutive draws, with no apply-side invalidation to hide a leak.
        zcls::camera_set_position(camera, 50.0f, 8.0f, 0.0f);
        EXPECT(zcls::camera_matrices(camera, camera_data, nullptr) == 0);
        zcls::horizon_follow();
        zcls::interp::settle_world_caches();
        EXPECT((sun_data->get<uint32_t>(0) & kWorldStale) == 0);
        EXPECT(near(sun_data->floats(0x60)[9], 52.0f + sky_x));
        EXPECT(near(sun_data->floats(0x60)[10],
                    (follower_slot == 2 ? 8.0f : 7.0f) + sky_y + 3.0f));
        EXPECT(near(sun_data->floats(0x60)[11], -10.0f));
        zmth::pop();
        zcls::scene_walk().camera = saved_camera;
        zcls::interp::clear();
        camera_data->nodes[follower_slot] = nullptr;
        zcls::node_unlink(sky, sun);
        zcls::node_unlink(horizon, sky);
        zcls::node_delete(sun);
        zcls::node_delete(sky);
        zcls::node_delete(horizon);
        zcls::node_delete(camera);
      }
    }
  }
}

// A node drawn at a blended place gets its sphere-stale bit (+0x2c bit 0)
// before and after each draw, so every draw between two steps works out its
// sphere from its own place; a node not blended keeps the bit as it was.
TEST(interp_a_blended_node_gets_its_sphere_worked_out_each_draw) {
  constexpr uint32_t kSphereStale = 1;
  zcls::interp::clear();
  zcls::Node* moving = zcls::object3d_create();
  zcls::Node* still = zcls::object3d_create();
  EXPECT(moving != nullptr && still != nullptr);
  if (!moving || !still) return;
  float m[12];
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(moving, m);
  zcls::object3d_set_matrix(still, m);
  zcls::interp::record();
  yaw_at(0, 2, m);
  zcls::object3d_set_matrix(moving, m);
  zcls::interp::record();
  for (zcls::Node* n : {moving, still})
    n->put<uint32_t>(0x2c, n->get<uint32_t>(0x2c) & ~kSphereStale);
  zcls::interp::apply(0.5f);
  EXPECT((moving->get<uint32_t>(0x2c) & kSphereStale) != 0);
  EXPECT((still->get<uint32_t>(0x2c) & kSphereStale) == 0);
  moving->put<uint32_t>(0x2c, moving->get<uint32_t>(0x2c) & ~kSphereStale);  // a renderer's refresh
  zcls::interp::restore();
  EXPECT((moving->get<uint32_t>(0x2c) & kSphereStale) != 0);
  EXPECT((still->get<uint32_t>(0x2c) & kSphereStale) == 0);
  zcls::interp::clear();
}

TEST(interp_snaps_a_jump_and_a_new_node) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  float m[12];
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  zcls::interp::apply(0.5f);  // one record: nothing to blend from
  EXPECT(local_of(node)[9] == 0.0f);
  zcls::interp::restore();
  yaw_at(0, zcls::interp::kSnapDistance + 10.0f, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  zcls::interp::apply(0.5f);  // farther than a step allows: drawn where it is
  EXPECT(local_of(node)[9] == zcls::interp::kSnapDistance + 10.0f);
  zcls::interp::restore();
  zcls::interp::clear();
}

// A node placed between frames (outside a step) is drawn where it was put and
// keeps that place; the blend of its older records never overwrites it.
TEST(interp_node_moved_outside_a_step_keeps_its_place) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  float m[12];
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  yaw_at(0, 1, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  yaw_at(0, 20, m);  // placed by something outside the step
  zcls::object3d_set_matrix(node, m);
  zcls::interp::apply(0.5f);
  EXPECT(local_of(node)[9] == 20.0f);
  zcls::interp::restore();
  EXPECT(local_of(node)[9] == 20.0f);
  zcls::interp::clear();
}

// A node that stands still: whatever a draw does to its world cache must be undone to the
// byte, and a place the draw itself gives it must stand.
TEST(interp_a_still_node_gets_back_what_the_draw_found) {
  constexpr uint32_t kWorldStale = 0x20;
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  auto* data = static_cast<zcls::Object3d*>(node->data);
  float* const world = data->floats(0x60);
  float place[12];
  yaw_at(0, 3, place);
  zcls::object3d_set_matrix(node, place);
  zcls::interp::record();
  zcls::interp::record();

  // The cache differs from the record: what the draw found counts, not what was recorded.
  for (const float found : {world[9], 41.0f}) {
    world[9] = found;
    data->put<uint32_t>(0x00, data->get<uint32_t>(0x00) | kWorldStale);
    const uint32_t flags_found = data->get<uint32_t>(0x00);
    zcls::interp::apply(0.5f);
    EXPECT(local_of(node)[9] == 3.0f);
    world[9] = -7.0f;  // the draw rebuilds the cache
    data->put<uint32_t>(0x00, flags_found & ~kWorldStale);
    zcls::interp::restore();
    EXPECT(world[9] == found);
    EXPECT(data->get<uint32_t>(0x00) == flags_found);
  }

  zcls::interp::apply(0.5f);
  yaw_at(0, 8, place);
  zcls::object3d_set_matrix(node, place);  // the draw moves the node itself
  zcls::interp::restore();
  EXPECT(local_of(node)[9] == 8.0f);

  // A step between apply and restore must not change what the late restore gives back.
  zcls::interp::record();
  zcls::interp::record();
  const float world_found = world[9];
  zcls::interp::apply(0.5f);
  world[9] = 55.0f;
  zcls::interp::record();
  zcls::interp::restore();
  EXPECT(world[9] == world_found);
  zcls::interp::clear();
}

// Nodes are compared by their bytes: a change in any one of a transform's twelve numbers counts,
// even one as small as the sign of a zero, and a number that is not a number equals itself.
TEST(interp_a_change_in_any_number_of_a_transform_is_noticed) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  float* const local = local_of(node);
  for (int i = 0; i < 12; ++i) {
    local[i] = 0.0f;
    zcls::interp::record();
    zcls::interp::record();
    zcls::interp::apply(0.5f);
    local[i] = -0.0f;  // the draw writes to the node itself, so its value must stand
    zcls::interp::restore();
    EXPECT(std::signbit(local[i]));
  }
  // Unchanged, and so put back, although a NaN is never equal to itself as a number.
  float* const world = static_cast<zcls::Object3d*>(node->data)->floats(0x60);
  local[4] = std::nanf("");
  world[9] = 12.0f;
  zcls::interp::record();
  zcls::interp::apply(0.5f);
  world[9] = -1.0f;
  zcls::interp::restore();
  EXPECT(world[9] == 12.0f);
  zcls::interp::clear();
}

// Random steps, several draws each, against a second and plain working-out of every place.
TEST(interp_random_steps_blend_and_restore_as_worked_out_by_hand) {
  constexpr int kNodes = 40, kSteps = 120, kDraws = 3;
  struct Expected {
    zcls::Node* node = nullptr;
    float previous = 0, current = 0;  // the x places at the last two steps
    bool restart = true;              // the next step takes both ends from where it is
  };
  zcls::interp::clear();
  std::vector<Expected> all(kNodes);
  for (Expected& e : all) {
    e.node = zcls::object3d_create();
    EXPECT(e.node != nullptr);
    if (!e.node) return;
  }
  uint32_t seed = 1150;
  const auto one_in = [&seed](uint32_t n) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 16) % n == 0;
  };
  const auto put_at = [](zcls::Node* node, float x) {
    float place[12];
    yaw_at(0, x, place);
    zcls::object3d_set_matrix(node, place);
  };
  int wrong_places = 0, not_given_back = 0;
  for (int step = 0; step < kSteps; ++step) {
    for (Expected& e : all) {
      float x = local_of(e.node)[9];
      const bool moves = one_in(3);  // most stand still
      if (moves) {
        x += 0.5f;
        put_at(e.node, x);
      }
      e.previous = e.restart ? x : e.current;
      e.current = x;
      e.restart = false;
    }
    zcls::interp::record();
    for (int draw = 0; draw < kDraws; ++draw) {
      for (Expected& e : all)
        if (one_in(50)) {  // placed between two draws, outside a step
          put_at(e.node, e.current + 2.0f);
          e.current += 2.0f;
          e.restart = true;
        }
      std::vector<std::array<uint8_t, sizeof(zcls::Object3d::raw)>> found(all.size());
      const auto data_of = [](const Expected& e) {
        return static_cast<zcls::Object3d*>(e.node->data)->raw;
      };
      for (size_t i = 0; i < all.size(); ++i)
        std::memcpy(found[i].data(), data_of(all[i]), found[i].size());
      const float alpha = 0.25f * float(draw + 1);
      zcls::interp::apply(alpha);
      for (const Expected& e : all) {
        const float x = e.restart ? e.current : e.previous + (e.current - e.previous) * alpha;
        if (!near(local_of(e.node)[9], x)) ++wrong_places;
      }
      for (const Expected& e : all)  // the draw works out some world caches
        if (one_in(2)) static_cast<zcls::Object3d*>(e.node->data)->floats(0x60)[9] = -1.0f;
      zcls::interp::restore();
      for (size_t i = 0; i < all.size(); ++i)
        if (std::memcmp(found[i].data(), data_of(all[i]), found[i].size()) != 0) ++not_given_back;
    }
  }
  EXPECT(wrong_places == 0);
  EXPECT(not_given_back == 0);
  zcls::interp::clear();
}

TEST(interp_forgotten_node_starts_fresh) {
  zcls::interp::clear();
  zcls::Node* node = zcls::object3d_create();
  EXPECT(node != nullptr);
  if (!node) return;
  float m[12];
  yaw_at(0, 0, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  zcls::interp::forget(node);  // as node_slot_free does
  yaw_at(0, 3, m);
  zcls::object3d_set_matrix(node, m);
  zcls::interp::record();
  zcls::interp::apply(0.5f);  // no record from before the reuse
  EXPECT(local_of(node)[9] == 3.0f);
  zcls::interp::restore();
  zcls::interp::clear();
}

// Ours (#781): PhotoDrawScope strictly restores draw-moved transforms, camera
// data/flags/zones/caches, and node flags, unlike normal restore() which lets
// draw-moved transforms stand. Subsequent interpolation records remain intact,
// and exceptional exits restore all state and clear photo_drawing().
TEST(interp_photo_draw_scope_strictly_restores_draw_moved_state_and_exceptions) {
    zcls::interp::clear();
    zcls::Node *obj = zcls::object3d_create();
    zcls::Node *cam = zcls::camera_create();
    zcls::Node *horizon = zcls::object3d_create();
    EXPECT(obj != nullptr && cam != nullptr && horizon != nullptr);
    if (!obj || !cam || !horizon)
        return;

    float m[12];
    yaw_at(0, 0, m);
    zcls::object3d_set_matrix(obj, m);
    zcls::camera_set_position(cam, 1.0f, 2.0f, 3.0f);
    zcls::camera_set_rotation(cam, 0.1f, 0.2f, 0.3f);
    zcls::camera_set_horizon(cam, horizon);
    zcls::interp::record();

    yaw_at(0, 4, m);
    zcls::object3d_set_matrix(obj, m);
    zcls::camera_set_position(cam, 5.0f, 6.0f, 7.0f);
    zcls::camera_set_rotation(cam, 0.3f, 0.4f, 0.5f);
    zcls::interp::record();

    auto *obj_data = static_cast<zcls::Object3d *>(obj->data);
    auto *cam_data = static_cast<zcls::Camera *>(cam->data);
    cam_data->put<int32_t>(0x1e0, 1);
    const uint8_t forced_zone[4] = {1, 7, 0xff, 0xff};
    std::memcpy(cam_data->raw + 0x1e4, forced_zone, 4);
    std::memcpy(zmod::zones().list, forced_zone, 4);

    uint8_t saved_obj_raw[sizeof(obj->raw)];
    uint8_t saved_obj_data[sizeof(obj_data->raw)];
    uint8_t saved_cam_raw[sizeof(cam->raw)];
    uint8_t saved_cam_data[sizeof(cam_data->raw)];
    std::memcpy(saved_obj_raw, obj->raw, sizeof saved_obj_raw);
    std::memcpy(saved_obj_data, obj_data->raw, sizeof saved_obj_data);
    std::memcpy(saved_cam_raw, cam->raw, sizeof saved_cam_raw);
    std::memcpy(saved_cam_data, cam_data->raw, sizeof saved_cam_data);

    // Ours (#781): subview fog setters dirty the world's pending state even
    // when they put the old range back; a non-default fog type must survive.
    zcls::Node *fog_world = zcls::node_alloc();
    fog_world->put<int32_t>(0x34, 2);
    auto *world_data = new zcls::World{};
    fog_world->data = world_data;
    world_data->put<uint32_t>(0x10, 0);
    const zcls::World saved_world = *world_data;
    const zcls::UpdateHooks saved_update_hooks = zcls::update_hooks();
    const zcls::SegmentOptions saved_segment_options = zcls::segment_options();
    zcls::ListItem *const pending_nodes = zcls::list_head(zcls::kChanged);
    const int32_t pending_count = zcls::list_count(zcls::kChanged);

    // First, verify PhotoDrawScope blends at entry_alpha and strictly restores
    // even when drawing moves both the object and the camera and mutates zones/flags.
    EXPECT(!zcls::interp::photo_drawing());
    {
        zcls::interp::PhotoDrawScope scope(0.5f);
        EXPECT(zcls::interp::photo_drawing());
        EXPECT(near(local_of(obj)[9], 2.0f));
        EXPECT(zcls::update_hooks().update_node == nullptr);
        EXPECT(zcls::update_hooks().frame_update == nullptr);
        EXPECT(zcls::update_hooks().pending == nullptr);
        // The real zone probe queries ground and must not consume pending nodes.
        zcls::GroundHits hits;
        const float probe[3] = {0.0f, 10.0f, 0.0f};
        zcls::ground_below(fog_world, probe, &hits);
        EXPECT(zcls::list_head(zcls::kChanged) == pending_nodes);
        EXPECT(zcls::list_count(zcls::kChanged) == pending_count);
        zcls::segment_options().exclude = 0x40000;
        EXPECT(near(cam_data->get<float>(0x14), 3.0f));

        // Mutate object transform, object flags/cache, node flags, camera data, zones and host
        // pointers.
        yaw_at(45, 99.0f, m);
        std::memcpy(obj_data->floats(0x30), m, sizeof m);
        obj_data->put<uint32_t>(0, obj_data->get<uint32_t>(0) ^ 0x21u);
        obj->set_flags(obj->flags() ^ 4u);
        cam_data->put<int32_t>(0x1e0, 0);
        zcls::camera_set_position(cam, 100.0f, 200.0f, 300.0f);
        zcls::camera_set_rotation(cam, -0.5f, 1.5f, 0.25f);
        zmod::zone_reset(zmod::zones().list);
        cam_data->nodes[2] = nullptr;
        zcls::world_set_fog_type(fog_world, 1);
        zcls::world_set_fog_range(fog_world, 10.0f, 20.0f);
    }
    EXPECT(!zcls::interp::photo_drawing());
    EXPECT(std::memcmp(obj->raw, saved_obj_raw, sizeof saved_obj_raw) == 0);
    EXPECT(std::memcmp(obj_data->raw, saved_obj_data, sizeof saved_obj_data) == 0);
    EXPECT(std::memcmp(cam->raw, saved_cam_raw, sizeof saved_cam_raw) == 0);
    EXPECT(std::memcmp(cam_data->raw, saved_cam_data, sizeof saved_cam_data) == 0);
    EXPECT(cam_data->nodes[2] == horizon);
    EXPECT(zcls::update_hooks().update_node == saved_update_hooks.update_node);
    EXPECT(zcls::update_hooks().frame_update == saved_update_hooks.frame_update);
    EXPECT(zcls::update_hooks().pending == saved_update_hooks.pending);
    EXPECT(zcls::segment_options().exclude == saved_segment_options.exclude);
    EXPECT(std::memcmp(world_data->raw, saved_world.raw, sizeof saved_world.raw) == 0);
    EXPECT(std::memcmp(zmod::zones().list, forced_zone, 4) == 0);

    // Subsequent normal interpolation must still work from the preserved records.
    zcls::interp::apply(0.25f);
    EXPECT(near(local_of(obj)[9], 1.0f));
    EXPECT(near(cam_data->get<float>(0x14), 2.0f));
    // Contrast with normal restore: a draw-moved transform stands on normal restore().
    yaw_at(0, 77.0f, m);
    std::memcpy(obj_data->floats(0x30), m, sizeof m);
    zcls::interp::restore();
    EXPECT(local_of(obj)[9] == 77.0f);

    // Put object back and verify exceptional exit from PhotoDrawScope strictly restores,
    // including matrix stack, renderer fog copies, and model light state.
    std::memcpy(obj_data->raw, saved_obj_data, sizeof saved_obj_data);
    zmod::Light model_light{};
    const uint16_t original_light_color = 0x1234;
    model_light.color = original_light_color;
    const float original_light_timer = 0.25f;
    std::memcpy(model_light.raw + 0x10, &original_light_timer, sizeof original_light_timer);
    zmod::Model dummy_model{};
    const uint32_t one_light = 1;
    std::memcpy(dummy_model.header + 0x20, &one_light, sizeof one_light);
    dummy_model.lights = &model_light;
    obj->model = &dummy_model;

    const zrndr::DeviceFog saved_device_fog = zrndr::device_fog();
    const zrndr::FogColor saved_fog_color = zrndr::fog_color();
    const zrndr::FogColor saved_light_color = zrndr::light_color();
    const zrndr::FogColor saved_mix_color = zrndr::mix_color();
    const int saved_stack_top = zmth::matrix_stack().top;

    bool caught = false;
    try {
        zcls::interp::PhotoDrawScope scope(0.5f);
        EXPECT(zcls::interp::photo_drawing());
        yaw_at(0, 88.0f, m);
        std::memcpy(obj_data->floats(0x30), m, sizeof m);
        cam_data->put<int32_t>(0x1e0, 0);
        model_light.color = 0x5678;
        const float mutated_timer = 9.0f;
        std::memcpy(model_light.raw + 0x10, &mutated_timer, sizeof mutated_timer);
        zrndr::device_fog().color[0] = 123.0f;
        zrndr::fog_color().packed = 0x4321;
        zrndr::light_color().packed = 0x8765;
        zrndr::mix_color().packed = 0x1357;
        zmth::Mat34 leaked_matrix{};
        zmth::push(&leaked_matrix);
        zcls::world_set_fog_type(fog_world, 1);
        throw std::runtime_error("simulated draw failure");
    } catch (const std::runtime_error &) {
        caught = true;
    }
    EXPECT(caught);
    EXPECT(std::memcmp(world_data->raw, saved_world.raw, sizeof saved_world.raw) == 0);
    EXPECT(!zcls::interp::photo_drawing());
    EXPECT(std::memcmp(obj_data->raw, saved_obj_data, sizeof saved_obj_data) == 0);
    EXPECT(std::memcmp(cam_data->raw, saved_cam_data, sizeof saved_cam_data) == 0);
    EXPECT(model_light.color == original_light_color);
    float restored_light_timer = 0.0f;
    std::memcpy(&restored_light_timer, model_light.raw + 0x10, sizeof restored_light_timer);
    EXPECT(restored_light_timer == original_light_timer);
    EXPECT(std::memcmp(&zrndr::device_fog(), &saved_device_fog, sizeof saved_device_fog) == 0);
    EXPECT(std::memcmp(&zrndr::fog_color(), &saved_fog_color, sizeof saved_fog_color) == 0);
    EXPECT(std::memcmp(&zrndr::light_color(), &saved_light_color, sizeof saved_light_color) == 0);
    EXPECT(std::memcmp(&zrndr::mix_color(), &saved_mix_color, sizeof saved_mix_color) == 0);
    EXPECT(zmth::matrix_stack().top == saved_stack_top);

    obj->model = nullptr;
    zcls::node_delete(fog_world);
    zcls::interp::clear();
    zcls::node_delete(horizon);
    zcls::node_delete(cam);
    zcls::node_delete(obj);
}

// Ours (#781): photo horizon borrow must mark the follower subtree's bounds and
// world caches stale so a child under cam->nodes[2] is placed and passes frustum
// culling at the borrowed camera pose (and is strictly restored afterward).
TEST(interp_photo_horizon_child_placed_and_culled_at_borrowed_camera) {
    zcls::interp::clear();
    zcls::update_changed();

    zcls::Node *world_node = zcls::node_alloc();
    world_node->put<int32_t>(0x34, 2);
    auto *world_data = new zcls::World{};
    std::memset(world_data->raw, 0, sizeof world_data->raw);
    world_node->data = world_data;

    zcls::Node *window_node = zcls::window_create();
    zcls::window_set_origin(window_node, 0, 0);
    zcls::window_set_size(window_node, 640, 480);

    zcls::Node *camera_node = zcls::camera_create();
    zcls::camera_set_world(camera_node, world_node);
    zcls::camera_set_window(camera_node, window_node);
    zcls::camera_set_clip(camera_node, 1.0f, 100.0f);
    zcls::camera_set_fov_angles(camera_node, 1.0471976f, 0.7853982f);
    zcls::camera_set_position(camera_node, 0.0f, 0.0f, 0.0f);
    zcls::camera_set_rotation(camera_node, 0.0f, 0.0f, 0.0f);

    zcls::Node *horizon_node = zcls::object3d_create();
    zcls::Node *child_node = zcls::object3d_create();
    zcls::Node *sibling_node = zcls::object3d_create();
    zcls::node_link(horizon_node, child_node);
    // Two children ensure draw_children passes mode == 2 (> 1) so frustum culling runs on
    // child_node.
    zcls::node_link(horizon_node, sibling_node);
    horizon_node->set_flags(horizon_node->flags() | 0x80004u | 0x100u);
    child_node->set_flags(child_node->flags() | 0x80004u | 0x100u);
    sibling_node->set_flags(sibling_node->flags() & ~4u);

    const float unit_box[6] = {-1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f};
    std::memcpy(horizon_node->raw + 0x74, unit_box, sizeof unit_box);
    std::memcpy(child_node->raw + 0x74, unit_box, sizeof unit_box);

    auto *horizon_data = static_cast<zcls::Object3d *>(horizon_node->data);
    auto *child_data = static_cast<zcls::Object3d *>(child_node->data);
    float identity_matrix[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    zcls::object3d_set_matrix(horizon_node, identity_matrix);
    identity_matrix[11] = -10.0f; // 10 units in front of horizon along -Z
    zcls::object3d_set_matrix(child_node, identity_matrix);
    zcls::update_changed();

    // Ours (#781): authored fixture bounds replace the absent model bounds;
    // update_changed() clears the box bit on model-free nodes.
    horizon_node->set_flags(horizon_node->flags() | 0x100u);
    child_node->set_flags(child_node->flags() | 0x100u);
    std::memcpy(horizon_node->raw + 0x74, unit_box, sizeof unit_box);
    std::memcpy(child_node->raw + 0x74, unit_box, sizeof unit_box);

    // Populate clean world caches and bounding spheres at the original origin (0, 0, -10).
    std::memcpy(horizon_data->floats(0x60), horizon_data->floats(0x30), 48);
    std::memcpy(child_data->floats(0x60), child_data->floats(0x30), 48);
    horizon_data->put<uint32_t>(0, horizon_data->get<uint32_t>(0) & ~0x20u);
    child_data->put<uint32_t>(0, child_data->get<uint32_t>(0) & ~0x20u);
    const float old_sphere_center[3] = {0.0f, 0.0f, -10.0f};
    const float old_sphere_radius = 2.0f;
    std::memcpy(horizon_node->raw + 0x64, old_sphere_center, sizeof old_sphere_center);
    std::memcpy(horizon_node->raw + 0x70, &old_sphere_radius, sizeof old_sphere_radius);
    std::memcpy(child_node->raw + 0x64, old_sphere_center, sizeof old_sphere_center);
    std::memcpy(child_node->raw + 0x70, &old_sphere_radius, sizeof old_sphere_radius);
    horizon_node->put<uint32_t>(0x2c, horizon_node->get<uint32_t>(0x2c) & ~1u);
    child_node->put<uint32_t>(0x2c, child_node->get<uint32_t>(0x2c) & ~1u);
    horizon_node->set_flags(horizon_node->flags() & ~0x80000000u);
    child_node->set_flags(child_node->flags() & ~0x80000000u);

    static_cast<zcls::Camera *>(camera_node->data)->nodes[2] = horizon_node;

    uint8_t saved_horizon_raw[sizeof(horizon_node->raw)];
    uint8_t saved_horizon_data[sizeof(horizon_data->raw)];
    uint8_t saved_child_raw[sizeof(child_node->raw)];
    uint8_t saved_child_data[sizeof(child_data->raw)];
    std::memcpy(saved_horizon_raw, horizon_node->raw, sizeof saved_horizon_raw);
    std::memcpy(saved_horizon_data, horizon_data->raw, sizeof saved_horizon_data);
    std::memcpy(saved_child_raw, child_node->raw, sizeof saved_child_raw);
    std::memcpy(saved_child_data, child_data->raw, sizeof saved_child_data);

    EXPECT(zcls::list_head(zcls::kChanged) == nullptr);
    {
        zcls::interp::PhotoDrawScope scope(0.0f);
        // Borrow camera far from the old origin so a stale sphere at (0,0,-10) would be culled.
        zcls::camera_set_position(camera_node, 500.0f, 0.0f, 500.0f);
        zcls::camera_set_rotation(camera_node, 0.0f, 0.0f, 0.0f);
        EXPECT(zcls::render_subtree(camera_node, horizon_node, 1) == 0);
        // List 7 must remain untouched while the child is placed and drawn at (500, 0, 490).
        EXPECT(zcls::list_head(zcls::kChanged) == nullptr);
        EXPECT((child_node->flags() & 0x80000000u) != 0);
        EXPECT(near(child_data->floats(0x60)[9], 500.0f));
        EXPECT(near(child_data->floats(0x60)[10], 0.0f));
        EXPECT(near(child_data->floats(0x60)[11], 490.0f));
    }
    EXPECT(zcls::list_head(zcls::kChanged) == nullptr);
    EXPECT(std::memcmp(horizon_node->raw, saved_horizon_raw, sizeof saved_horizon_raw) == 0);
    EXPECT(std::memcmp(horizon_data->raw, saved_horizon_data, sizeof saved_horizon_data) == 0);
    EXPECT(std::memcmp(child_node->raw, saved_child_raw, sizeof saved_child_raw) == 0);
    EXPECT(std::memcmp(child_data->raw, saved_child_data, sizeof saved_child_data) == 0);

    zcls::interp::clear();
    zcls::node_delete(sibling_node);
    zcls::node_delete(child_node);
    zcls::node_delete(horizon_node);
    zcls::node_delete(camera_node);
    zcls::node_delete(window_node);
    zcls::node_delete(world_node);
}

namespace {
bool g_sky_seen = false;
bool g_sky_cache_seen = false;
int g_sky_marker_draws = 0;
void note_sky_marker(zcls::Node *) {
    ++g_sky_marker_draws;
    g_sky_seen = zvid::draw_state().native_sky;
    g_sky_cache_seen = zcls::scene_walk().sky_scope != nullptr;
}

zcls::Node *make_world_node() {
    zcls::Node *world_node = zcls::node_alloc();
    world_node->put<int32_t>(0x34, 2);
    auto *world_data = new zcls::World{};
    std::memset(world_data->raw, 0, sizeof world_data->raw);
    world_node->data = world_data;
    return world_node;
}

zcls::Node *make_camera(zcls::Node *world_node) {
    zcls::Node *camera_node = zcls::camera_create();
    zcls::camera_set_world(camera_node, world_node);
    return camera_node;
}
}  // namespace

// The receiver only records the real native producer's values. It never
// supplies a camera or projection for the production capture code to read.
TEST(interp_drawn_camera_sidecar_uses_the_blended_world_walk) {
  struct Receiver : platform::Render3D {
    std::vector<platform::DrawnCamera> cameras;
    zcls::Node* watched{};
    unsigned begins{}, finishes{}, resets{};
    bool last_drawn = true;
    float begin_x{}, finish_x{};
    void begin_drawn_frame(std::uintptr_t, std::uint32_t) override {
      ++begins; begin_x = camera_x(watched);
    }
    void end_drawn_frame(bool drawn = true) override {
      ++finishes; finish_x = camera_x(watched); last_drawn = drawn;
    }
    void reset_drawn_camera_history() override { ++resets; }
    bool wants_drawn_camera() const override { return true; }
    void capture_drawn_camera(const platform::DrawnCamera& camera) override { cameras.push_back(camera); }
    int32_t create_texture(int, int, const uint8_t*, uint8_t) override { return -1; }
    void release_texture(int32_t) override {}
    void update_texture(int32_t, int, int, const uint8_t*) override {}
    void set_viewport(int, int, int, int) override {}
    void clear(bool, uint8_t, uint8_t, uint8_t) override {}
    void begin_scene() override {}
    void end_scene() override {}
    void draw(platform::Primitive, const platform::TLVertex*, int, const platform::DrawState&) override {
      throw std::runtime_error("Unexpected geometry in empty camera fixture");
    }
    void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
    void present() override {}
  } receiver;
  auto* previous_receiver = zvid::render3d();
  const auto previous_view = zmth::view();
  const auto previous_projection = zmth::projection();
  const auto previous_walk = zcls::scene_walk();
  const auto previous_stack = zmth::matrix_stack();
  zcls::interp::clear();
  zcls::Node* world = make_world_node();
  zcls::world_set_origin(world, -50.f, 50.f);
  zcls::world_set_size(world, 100.f, -100.f);
  zcls::world_make_grid(world, 100.f, -100.f);
  zcls::Node* camera = make_camera(world);
  zcls::Node* window = zcls::window_create();
  zcls::camera_set_window(camera, window);
  zcls::window_set_size(window, 32, 32);
  zcls::camera_set_clip(camera, 1.f, 100.f);
  zcls::camera_set_fov_angles(camera, 1.0471976f, .7853982f);
  zcls::camera_set_position(camera, 1.f, 2.f, 3.f);
  zcls::interp::record();
  zcls::camera_set_position(camera, 3.f, 2.f, 3.f);
  zcls::interp::record();
  zcls::Camera exact = *static_cast<zcls::Camera*>(camera->data);
  zvid::set_render3d(&receiver);
  zcls::interp::apply(.25f);
  for (auto purpose : {platform::ProducerPurpose::MainWorld, platform::ProducerPurpose::WorldZoom}) {
    zvid::ProducerPurposeScope scope(purpose);
    EXPECT(zcls::render_world(camera, 0) == 0);
  }
  EXPECT(receiver.cameras.size() == 2);
  if (receiver.cameras.size() == 2) {
    EXPECT(receiver.cameras[0].view.purpose == platform::ProducerPurpose::MainWorld);
    EXPECT(receiver.cameras[1].view.purpose == platform::ProducerPurpose::WorldZoom);
    EXPECT(near(receiver.cameras[0].view.camera[9], 1.5f));
    EXPECT(receiver.cameras[0].node == reinterpret_cast<std::uintptr_t>(camera));
    EXPECT(receiver.cameras[0].view.projection.near_z == 1.f);
    EXPECT(receiver.cameras[0].view.camera_rect.width == 32);
    EXPECT(std::memcmp(receiver.cameras[1].inverse.data(), zmth::view().view.m, 48) == 0);
  }
  zcls::interp::restore();
  EXPECT(std::memcmp(static_cast<zcls::Camera*>(camera->data)->raw, exact.raw, sizeof exact.raw) == 0);
  if (!receiver.cameras.empty()) EXPECT(near(receiver.cameras[0].view.camera[9], 1.5f));

  // Exercise CoreState itself: its begin/end must both see the blend, while
  // the caller sees the restored exact pose. The mock engine emits no world.
  struct Engine : mech3::Engine {
    bool fail_hud = false;
    bool escape = false;
    bool multiplayer = false;
    unsigned flips{}, quit_prompts{};
    uint32_t key_state(int32_t key) override { return key == 1 && escape ? 1 : 0; }
    uint32_t vcall(mech3::Handle, uint32_t slot,
                   std::initializer_list<zgame::Arg>) override {
      return slot == 0x2c && multiplayer ? 3 : 0;
    }
    void video_flip(int32_t, int32_t, int32_t, int32_t) override { ++flips; }
    void message_box_quit_prompt(mech3::Handle) override { ++quit_prompts; }
    void hud_draw_begin(float) override {
      if (fail_hud) throw std::runtime_error("authored missing draw");
    }
    uint32_t unported(const char*, std::initializer_list<zgame::Arg>) override { return 0; }
  } engine;
  auto* previous_app = mech3::app_if_any();
  const auto previous_timer = ztimer::state();
  const bool previous_fixed = mech3::fixed_step_enabled();
  const auto previous_step = mech3::mission_fixed_step();
  {
    mech3::Mech3App app(&engine);
    mech3::set_app(&app);
    mech3::set_fixed_step_enabled(true);
    mech3::mission_fixed_step().reset();
    (void)mech3::mission_fixed_step().feed(mech3::FixedStep::kStepSeconds * .25);
    ztimer::state().dt = 0;
    receiver.watched = camera;
    mech3::CoreState core;
    (void)core.frame();
    EXPECT(receiver.begins == 1 && receiver.finishes == 1);
    EXPECT(!receiver.last_drawn);
    EXPECT(near(receiver.begin_x, 1.5f) && near(receiver.finish_x, 1.5f));
    EXPECT(camera_x(camera) == 3.f);
    core.renderer_ = mech3::CoreState::kHardware;
    EXPECT(!core.frame() && receiver.last_drawn);
    for (bool multiplayer : {false, true}) {
      engine.multiplayer = multiplayer;
      engine.escape = true;
      const auto before_flips = engine.flips;
      const auto before_prompts = engine.quit_prompts;
      EXPECT(core.frame() == !multiplayer);
      EXPECT(!receiver.last_drawn);
      EXPECT(engine.flips == before_flips + unsigned(multiplayer));
      EXPECT(engine.quit_prompts == before_prompts + unsigned(multiplayer));
    }
    engine.escape = false;
    engine.multiplayer = false;
    for (auto path : {mech3::CoreState::kSoftware, mech3::CoreState::kDoubled,
                      mech3::CoreState::kNone}) {
      core.renderer_ = path;
      EXPECT(!core.frame() && !receiver.last_drawn);
    }
    core.renderer_ = mech3::CoreState::kHardware;
    engine.fail_hud = true;
    const auto before_exception = receiver.begins;
    bool aborted = false;
    try { (void)core.frame(); } catch (const std::runtime_error&) { aborted = true; }
    EXPECT(aborted && receiver.begins == before_exception + 1 &&
           receiver.finishes == receiver.begins && !receiver.last_drawn);
    EXPECT(camera_x(camera) == 3.f);
    core.suspend(0);
    EXPECT(receiver.resets == 1);
    core.resume(0);
    EXPECT(receiver.resets == 2);
    core.leave();
    EXPECT(receiver.resets == 3);
  }
  mech3::set_app(previous_app);
  mech3::set_fixed_step_enabled(previous_fixed);
  mech3::mission_fixed_step() = previous_step;
  ztimer::state() = previous_timer;

  // Recording-time cut accounting: one epoch bump per cut step across multiple
  // drawn frames (120 Hz over 30 Hz steps), and intermediate undrawn cut steps
  // whose net displacement falls below the snapshot cut threshold.
  {
    CameraHistoryEnableScope enable_camera_history(true);
    zcls::interp::clear();
    zcls::camera_set_rotation(camera, 0.f, 0.f, 0.f);
    zcls::camera_set_position(camera, 1.f, 2.f, 3.f);
    zcls::interp::record();
    const auto before_pos_cut = zcls::interp::camera_history_epoch(camera);
    zcls::camera_set_position(camera, 100.f, 2.f, 3.f);
    zcls::interp::record();
    const auto after_pos_cut = zcls::interp::camera_history_epoch(camera);
    EXPECT(after_pos_cut == before_pos_cut + unsigned(kCameraHistoryAvailable));
    for (float alpha : {0.25f, 0.5f, 0.75f, 1.0f}) {
      zcls::interp::apply(alpha);
      EXPECT(zcls::interp::camera_history_epoch(camera) == after_pos_cut);
      EXPECT(near(camera_x(camera), 100.f));
      zcls::interp::restore();
    }
    const auto before_angle_cut = zcls::interp::camera_history_epoch(camera);
    zcls::camera_set_rotation(camera, 0.f, 2.0f, 0.f);
    zcls::interp::record();
    const auto after_angle_cut = zcls::interp::camera_history_epoch(camera);
    EXPECT(after_angle_cut == before_angle_cut + unsigned(kCameraHistoryAvailable));
    for (float alpha : {0.25f, 0.5f, 0.75f, 1.0f}) {
      zcls::interp::apply(alpha);
      EXPECT(zcls::interp::camera_history_epoch(camera) == after_angle_cut);
      EXPECT(near(static_cast<const zcls::Camera*>(camera->data)->get<float>(0x24), 2.0f));
      zcls::interp::restore();
    }

    // Two steps between draws: first cuts (+60 m), second retreats (-15 m) for a
    // net +45 m move below kSnapDistance. The intermediate cut still bumps epoch
    // once while the second step blends normally.
    zcls::interp::clear();
    zcls::camera_set_rotation(camera, 0.f, 0.f, 0.f);
    zcls::camera_set_position(camera, 0.f, 2.f, 3.f);
    zcls::interp::record();
    const auto before_two_step_pos = zcls::interp::camera_history_epoch(camera);
    zcls::camera_set_position(camera, 60.f, 2.f, 3.f);
    zcls::interp::record();
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_two_step_pos + unsigned(kCameraHistoryAvailable));
    zcls::camera_set_position(camera, 45.f, 2.f, 3.f);
    zcls::interp::record();
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_two_step_pos + unsigned(kCameraHistoryAvailable));
    zcls::interp::apply(0.75f);
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_two_step_pos + unsigned(kCameraHistoryAvailable));
    EXPECT(near(camera_x(camera), 48.75f));
    zcls::interp::restore();

    // Same two-step undrawn cut check for angular cuts (+2.0 rad then -0.8 rad,
    // net +1.2 rad below kCameraSnapAngle).
    const auto before_two_step_angle = zcls::interp::camera_history_epoch(camera);
    zcls::camera_set_rotation(camera, 0.f, 2.0f, 0.f);
    zcls::interp::record();
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_two_step_angle + unsigned(kCameraHistoryAvailable));
    zcls::camera_set_rotation(camera, 0.f, 1.2f, 0.f);
    zcls::interp::record();
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_two_step_angle + unsigned(kCameraHistoryAvailable));
    zcls::interp::apply(0.75f);
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_two_step_angle + unsigned(kCameraHistoryAvailable));
    EXPECT(near(static_cast<const zcls::Camera*>(camera->data)->get<float>(0x24), 1.4f));
    zcls::interp::restore();
  }

  // PhotoDrawScope must restore temporary apply-time epoch increments caused by
  // an outside-step camera move, both on normal exit and on exception unwind.
  {
    CameraHistoryEnableScope enable_camera_history(true);
    zcls::interp::clear();
    zcls::camera_set_rotation(camera, 0.f, 0.f, 0.f);
    zcls::camera_set_position(camera, 1.f, 2.f, 3.f);
    zcls::interp::record();
    const auto before_outside_move = zcls::interp::camera_history_epoch(camera);
    zcls::camera_set_position(camera, 5.f, 2.f, 3.f);  // moved outside a step
    {
      zcls::interp::PhotoDrawScope photo(.5f);
      EXPECT(zcls::interp::camera_history_epoch(camera) ==
             before_outside_move + unsigned(kCameraHistoryAvailable));
    }
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_outside_move);
    try {
      zcls::interp::PhotoDrawScope photo(.5f);
      EXPECT(kCameraHistoryAvailable
                 ? zcls::interp::camera_history_epoch(camera) > before_outside_move
                 : zcls::interp::camera_history_epoch(camera) == before_outside_move);
      throw std::runtime_error("authored photo draw failure");
    } catch (const std::runtime_error&) {}
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_outside_move);
    zcls::interp::apply(.5f);
    EXPECT(kCameraHistoryAvailable
               ? zcls::interp::camera_history_epoch(camera) > before_outside_move
               : zcls::interp::camera_history_epoch(camera) == before_outside_move);
    zcls::interp::restore();

    // Deterministic node/data reuse: forgetting and re-recording the exact same
    // camera node/data (and clearing/re-recording) must issue strictly higher
    // monotonic epochs, propagated through real render_world() MainWorld/WorldZoom.
    zcls::interp::clear();
    zcls::camera_set_rotation(camera, 0.f, 0.f, 0.f);
    zcls::camera_set_position(camera, 1.f, 2.f, 3.f);
    zcls::interp::record();
    const auto epoch_first = zcls::interp::camera_history_epoch(camera);
    receiver.cameras.clear();
    zcls::interp::apply(1.f);
    for (auto purpose : {platform::ProducerPurpose::MainWorld, platform::ProducerPurpose::WorldZoom}) {
      zvid::ProducerPurposeScope scope(purpose);
      EXPECT(zcls::render_world(camera, 0) == 0);
    }
    zcls::interp::restore();
    EXPECT(receiver.cameras.size() == 2);
    if (receiver.cameras.size() == 2) {
      EXPECT(receiver.cameras[0].view.purpose == platform::ProducerPurpose::MainWorld);
      EXPECT(receiver.cameras[1].view.purpose == platform::ProducerPurpose::WorldZoom);
      EXPECT(receiver.cameras[0].cut_epoch == epoch_first);
      EXPECT(receiver.cameras[1].cut_epoch == epoch_first);
    }

    zcls::interp::forget(camera);
    EXPECT(zcls::interp::camera_history_epoch(camera) == 0);
    zcls::interp::record();
    const auto epoch_after_forget = zcls::interp::camera_history_epoch(camera);
    EXPECT(kCameraHistoryAvailable ? epoch_after_forget > epoch_first
                                   : epoch_after_forget == 1);

    receiver.cameras.clear();
    zcls::interp::apply(1.f);
    {
      zvid::ProducerPurposeScope scope(platform::ProducerPurpose::MainWorld);
      EXPECT(zcls::render_world(camera, 0) == 0);
    }
    zcls::interp::restore();
    EXPECT(receiver.cameras.size() == 1 && receiver.cameras[0].cut_epoch == epoch_after_forget);

    zcls::interp::clear();
    zcls::interp::record();
    const auto epoch_after_clear = zcls::interp::camera_history_epoch(camera);
    EXPECT(kCameraHistoryAvailable ? epoch_after_clear > epoch_after_forget
                                   : epoch_after_clear == 1);

    // Off-counter advancement guard: disabled record/cut/apply/forget/clear must
    // never advance the global monotonic camera epoch counter.
    {
      CameraHistoryEnableScope disabled_guard(false);
      zcls::interp::clear();
      zcls::camera_set_position(camera, 1.f, 2.f, 3.f);
      zcls::interp::record();
      EXPECT(zcls::interp::camera_history_epoch(camera) == 1);
      zcls::camera_set_position(camera, 100.f, 2.f, 3.f);
      zcls::interp::record();
      EXPECT(zcls::interp::camera_history_epoch(camera) == 1);
      zcls::camera_set_position(camera, 105.f, 2.f, 3.f);
      zcls::interp::apply(.5f);
      EXPECT(zcls::interp::camera_history_epoch(camera) == 1);
      zcls::interp::restore();
      zcls::interp::forget(camera);
      zcls::interp::record();
      EXPECT(zcls::interp::camera_history_epoch(camera) == 1);
    }
    zcls::interp::clear();
    zcls::interp::record();
    EXPECT(zcls::interp::camera_history_epoch(camera) ==
           epoch_after_clear + unsigned(kCameraHistoryAvailable));
  }
  zvid::set_render3d(previous_receiver);
  zcls::interp::clear();
  zmod::retire_world_lights(static_cast<zcls::World*>(world->data));
  zcls::node_delete(camera);
  zcls::node_delete(window);
  zcls::node_delete(world);
  zmth::view() = previous_view;
  zmth::projection() = previous_projection;
  zcls::scene_walk() = previous_walk;
  zmth::matrix_stack() = previous_stack;
}

// The HUD's zoom window camera has no horizon of its own, but its walk of the
// world still draws the player camera's `horizon` dome. That dome must reach
// the renderer marked as sky, or the Core Critical range fade drops it and the
// main picture shows through the zoom window's sky.
TEST(scene_walk_zoom_camera_marks_the_world_horizon_as_sky) {
    zcls::interp::clear();
    zcls::update_changed();
    zcls::Node *world_node = make_world_node();
    zcls::world_set_origin(world_node, -50.0f, 50.0f);
    zcls::world_set_size(world_node, 100.0f, -100.0f);
    zcls::world_make_grid(world_node, 100.0f, -100.0f);
    zcls::Node *other_world_node = make_world_node();
    zcls::Node *player_camera = make_camera(world_node);
    zcls::Node *zoom_camera = make_camera(world_node);
    zcls::Node *other_world_camera = make_camera(other_world_node);
    zcls::Node *secondary_camera = make_camera(world_node);
    zcls::Node *worldless_camera = zcls::camera_create();
    zcls::Node *worldless_donor = zcls::camera_create();
    zcls::Node *window_node = zcls::window_create();
    zcls::window_set_origin(window_node, 0, 0);
    zcls::window_set_size(window_node, 640, 480);
    for (zcls::Node *camera : {player_camera, zoom_camera, other_world_camera}) {
        zcls::camera_set_window(camera, window_node);
        zcls::camera_set_clip(camera, 1.0f, 100.0f);
        zcls::camera_set_fov_angles(camera, 1.0471976f, 0.7853982f);
    }

    zcls::Node *horizon_node = zcls::object3d_create();
    zcls::Node *secondary_horizon = zcls::object3d_create();
    zcls::Node *ordinary_node = zcls::object3d_create();
    zcls::Node *marker = zcls::object3d_create();
    zcls::camera_set_horizon(player_camera, horizon_node);
    zcls::camera_set_horizon(worldless_donor, ordinary_node);
    zcls::world_link(world_node, horizon_node, -1, -1);

    // All three roots draw a child whose pre-draw hook reads the inherited sky marker.
    for (zcls::Node *root : {horizon_node, secondary_horizon, ordinary_node})
        zcls::node_link(root, marker);
    zcls::update_changed();
    for (zcls::Node *node : {horizon_node, secondary_horizon, ordinary_node, marker}) {
        node->set_flags(node->flags() | 0x80004u);
        node->put<float>(0x6c, -10.0f);
        node->put<float>(0x70, 1.0f);
        node->put<uint32_t>(0x2c, node->get<uint32_t>(0x2c) & ~1u);
    }
    // Following the player camera invalidates the sphere, so give the model-free
    // horizon bounds that keep it visible when the walk rebuilds the sphere.
    const float horizon_bounds[6] = {-1.0f, -1.0f, -11.0f, 1.0f, 1.0f, -9.0f};
    std::memcpy(horizon_node->raw + 0x74, horizon_bounds, sizeof horizon_bounds);
    horizon_node->set_flags(horizon_node->flags() | 0x100u);
    marker->put<uint32_t>(0x2c, marker->get<uint32_t>(0x2c) | 0x20u);
    {
        // Preserve the camera and renderer state changed by the walks.
        zcls::interp::PhotoDrawScope restore_draw_state(0.0f);
        zcls::SceneWalk &walk = zcls::scene_walk();
        walk.pre = note_sky_marker;
        walk.hidden_surface = 0;
        zvid::set_native_sky(false);

        auto check_draw = [&](zcls::Node *camera, zcls::Node *root, bool expected_sky) {
            walk.camera = static_cast<zcls::Camera *>(camera->data);
            zmth::Mat34 top;
            zmth::push(&top);
            zmth::load_identity();
            const int before_direct = g_sky_marker_draws;
            zcls::render_node(root, 1);
            zmth::pop();
            EXPECT(g_sky_marker_draws == before_direct + 1);
            EXPECT(!g_sky_cache_seen);
            EXPECT(g_sky_seen == expected_sky);
            EXPECT(!zvid::draw_state().native_sky);

            if (!zcls::camera_world(camera)) return;
            const int before_cached = g_sky_marker_draws;
            EXPECT(zcls::render_subtree(camera, root, 1) == 0);
            EXPECT(g_sky_marker_draws == before_cached + 1);
            EXPECT(g_sky_cache_seen);
            EXPECT(g_sky_seen == expected_sky);
            EXPECT(!zvid::draw_state().native_sky);
        };
        check_draw(zoom_camera, horizon_node, true);
        zcls::camera_set_horizon(secondary_camera, secondary_horizon);
        check_draw(zoom_camera, horizon_node, true);
        check_draw(zoom_camera, secondary_horizon, true);
        check_draw(zoom_camera, ordinary_node, false);
        check_draw(other_world_camera, horizon_node, false);
        check_draw(player_camera, horizon_node, true);
        check_draw(player_camera, secondary_horizon, false);
        check_draw(worldless_camera, ordinary_node, false);
        zcls::camera_set_horizon(worldless_camera, horizon_node);
        check_draw(worldless_camera, horizon_node, true);

        const int before_world = g_sky_marker_draws;
        EXPECT(zcls::render_world(zoom_camera, 0) == 0);
        EXPECT(g_sky_marker_draws == before_world + 1);
        EXPECT(g_sky_cache_seen);
        EXPECT(g_sky_seen);
        EXPECT(!zvid::draw_state().native_sky);

        // Drop the fixture's light owner before the scope restores the prior light list.
        zmod::retire_world_lights(static_cast<zcls::World *>(world_node->data));
    }
    zcls::interp::clear();
    zcls::world_remove_child(world_node, horizon_node);
    for (zcls::Node *root : {horizon_node, secondary_horizon, ordinary_node})
        zcls::node_unlink(root, marker);
    zcls::node_delete(marker);
    zcls::node_delete(ordinary_node);
    zcls::node_delete(secondary_horizon);
    zcls::node_delete(horizon_node);
    zcls::node_delete(worldless_donor);
    zcls::node_delete(worldless_camera);
    zcls::node_delete(secondary_camera);
    zcls::node_delete(other_world_camera);
    zcls::node_delete(zoom_camera);
    zcls::node_delete(player_camera);
    zcls::node_delete(window_node);
    zcls::node_delete(other_world_node);
    zcls::node_delete(world_node);
}

// Recording runs between the simulation and the drawing. Host cut detection must
// not change the rounding mode or exception flags that gameplay sees next.
TEST(interp_camera_record_preserves_guest_fp) {
  CameraHistoryEnableScope enable_camera_history(true);
  zcls::interp::clear();
  zcls::Node* camera = zcls::camera_create();
  EXPECT(camera != nullptr);
  if (!camera) return;
  struct CutCase {
    float from_pos[3];
    float from_rot[3];
    float to_pos[3];
    float to_rot[3];
    bool expect_cut;
  };
  const CutCase cases[] = {
      // Distance cut with fractional from/to position and rotation.
      {{0.3f, -1.7f, 2.9f}, {0.15f, -0.25f, 0.35f}, {61.7f, 0.4f, 4.2f}, {0.25f, -0.15f, 0.45f}, true},
      // Angle cut (> pi/2) with fractional sub-threshold position move.
      {{0.3f, -1.7f, 2.9f}, {0.15f, -0.25f, 0.35f}, {1.8f, -0.9f, 3.6f}, {0.25f, 1.85f, 0.45f}, true},
      // Non-cut path exercising both distance sqrt and all three angle remainder checks.
      {{0.3f, -1.7f, 2.9f}, {0.15f, -0.25f, 0.35f}, {1.8f, -0.9f, 3.6f}, {0.45f, 0.35f, -0.05f}, false},
  };
  for (int rounding : {FE_DOWNWARD, FE_UPWARD}) {
    for (const CutCase& cut_case : cases) {
      zcls::interp::clear();
      zcls::camera_set_position(camera, cut_case.from_pos[0], cut_case.from_pos[1], cut_case.from_pos[2]);
      zcls::camera_set_rotation(camera, cut_case.from_rot[0], cut_case.from_rot[1], cut_case.from_rot[2]);
      zcls::interp::record();
      const auto before_cut = zcls::interp::camera_history_epoch(camera);
      zcls::camera_set_position(camera, cut_case.to_pos[0], cut_case.to_pos[1], cut_case.to_pos[2]);
      zcls::camera_set_rotation(camera, cut_case.to_rot[0], cut_case.to_rot[1], cut_case.to_rot[2]);
      std::fenv_t saved;
      const bool saved_environment = std::fegetenv(&saved) == 0;
      EXPECT(saved_environment);
      if (!saved_environment) break;
      const bool set_rounding = std::fesetround(rounding) == 0;
      std::feclearexcept(FE_ALL_EXCEPT);
      std::feraiseexcept(FE_DIVBYZERO);
      const int flags_before = std::fetestexcept(FE_ALL_EXCEPT);
      zcls::interp::record();
      const int flags_after = std::fetestexcept(FE_ALL_EXCEPT);
      const int rounding_after = std::fegetround();
      std::fesetenv(&saved);
      EXPECT(set_rounding && rounding_after == rounding);
      EXPECT(flags_after == flags_before);
      const auto expected_cuts = unsigned(cut_case.expect_cut && kCameraHistoryAvailable);
      EXPECT(zcls::interp::camera_history_epoch(camera) == before_cut + expected_cuts);
    }
  }
  zcls::interp::clear();
  zcls::node_destroy(camera);
}

TEST(temporal_inputs_halton_and_motion_oracle) {
  using namespace mw34::temporal;
  // Phase length = ceil(8 * (output_width / internal_width)^2).
  EXPECT(jitter_phase_count(1920, 1920) == 8u);
  EXPECT(jitter_phase_count(1280, 1920) == 18u);
  EXPECT(jitter_phase_count(1286, 1920) == 18u);
  EXPECT(jitter_phase_count(960, 1920) == 32u);
  EXPECT(jitter_phase_count(3840, 1920) == 2u);

  const auto j0 = halton_jitter(0, 8);
  const auto j1 = halton_jitter(1, 8);
  const auto j8 = halton_jitter(8, 8);
  EXPECT(std::fabs(j0[0] - 0.0f) < 1e-6f && std::fabs(j0[1] - (1.0f / 3.0f - 0.5f)) < 1e-6f);
  EXPECT(std::fabs(j1[0] - (-0.25f)) < 1e-6f && std::fabs(j1[1] - (2.0f / 3.0f - 0.5f)) < 1e-6f);
  EXPECT(j8 == j0);

  const std::array<float, 4> proj{60.0f, -60.0f, 40.0f, 30.0f};
  auto make_c2w = [](float ex, float ey, float ez, float yaw) {
    const float c = std::cos(yaw), s = std::sin(yaw);
    return std::array<float, 12>{c, 0.f, -s, 0.f, 1.f, 0.f, s, 0.f, c, ex, ey, ez};
  };
  auto make_w2c = [](float ex, float ey, float ez, float yaw) {
    const float c = std::cos(yaw), s = std::sin(yaw);
    return std::array<float, 12>{c, 0.f, s, 0.f, 1.f, 0.f, -s, 0.f, c,
                                 -(ex * c - ez * s), -ey, -(ex * s + ez * c)};
  };

  // Static camera with nonzero jitter must produce exact zero motion.
  {
    const auto params = compose_view_motion_params(
        make_c2w(1.0f, 0.0f, 0.0f, 0.0f), make_w2c(1.0f, 0.0f, 0.0f, 0.0f),
        proj, proj, 1.0f, 500.0f, j1);
    const auto sample = evaluate_camera_motion(params, 40, 30, 1.0f / 20.0f);
    EXPECT(sample.valid && std::fabs(sample.dx) < 1e-5f && std::fabs(sample.dy) < 1e-5f);
  }
  // Camera moving +2m right along +X: static point at Z=20 shifts left in screen,
  // so prev - curr motion is +fx_int * 2 / 20 = +60 * 0.1 = +6.0 internal pixels.
  {
    const auto params = compose_view_motion_params(
        make_c2w(2.0f, 0.0f, 0.0f, 0.0f), make_w2c(0.0f, 0.0f, 0.0f, 0.0f),
        proj, proj, 1.0f, 500.0f, j1);
    const auto sample = evaluate_camera_motion(params, 40, 30, 1.0f / 20.0f);
    EXPECT(sample.valid && std::fabs(sample.dx - 6.0f) < 1e-4f && std::fabs(sample.dy) < 1e-4f);
    // Zero depth (sky/cleared) and depth beyond far_clip must be invalid.
    EXPECT(!evaluate_camera_motion(params, 40, 30, 0.0f).valid);
    EXPECT(!evaluate_camera_motion(params, 40, 30, 1.0f / 600.0f).valid);
  }
}

// Camera history cut detection defaults off and is short-circuited when disabled:
// record cuts must leave history_epoch unchanged and guest FP flags/rounding intact.
TEST(interp_camera_record_disabled_skips_cut_detection_and_preserves_fp) {
  EXPECT(!zcls::interp::camera_history_enabled());
  {
    CameraHistoryEnableScope enabled(true);
    EXPECT(zcls::interp::camera_history_enabled() == kCameraHistoryAvailable);
    zcls::interp::clear();
    EXPECT(zcls::interp::camera_history_enabled() == kCameraHistoryAvailable);
  }
  EXPECT(!zcls::interp::camera_history_enabled());
  CameraHistoryEnableScope disabled(false);
  zcls::interp::clear();
  zcls::Node* camera = zcls::camera_create();
  EXPECT(camera != nullptr);
  if (!camera) return;
  for (int rounding : {FE_DOWNWARD, FE_UPWARD}) {
    zcls::interp::clear();
    zcls::camera_set_position(camera, 0.3f, -1.7f, 2.9f);
    zcls::camera_set_rotation(camera, 0.15f, -0.25f, 0.35f);
    zcls::interp::record();
    const auto before_cut = zcls::interp::camera_history_epoch(camera);
    // Both distance and angle exceed cut thresholds, yet disabled mode must not bump epoch.
    zcls::camera_set_position(camera, 61.7f, 0.4f, 4.2f);
    zcls::camera_set_rotation(camera, 0.25f, 1.85f, 0.45f);
    std::fenv_t saved;
    const bool saved_environment = std::fegetenv(&saved) == 0;
    EXPECT(saved_environment);
    if (!saved_environment) break;
    const bool set_rounding = std::fesetround(rounding) == 0;
    std::feclearexcept(FE_ALL_EXCEPT);
    std::feraiseexcept(FE_DIVBYZERO);
    const int flags_before = std::fetestexcept(FE_ALL_EXCEPT);
    zcls::interp::record();
    const int flags_after = std::fetestexcept(FE_ALL_EXCEPT);
    const int rounding_after = std::fegetround();
    std::fesetenv(&saved);
    EXPECT(set_rounding && rounding_after == rounding);
    EXPECT(flags_after == flags_before);
    EXPECT(zcls::interp::camera_history_epoch(camera) == before_cut);
  }
  zcls::interp::clear();
  zcls::node_destroy(camera);
}
