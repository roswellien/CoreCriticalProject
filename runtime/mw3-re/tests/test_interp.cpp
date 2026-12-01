#include <cmath>

#include "check.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_world.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zclass/window.h"

// #485 (docs/fixed-step.md): frames drawn between simulation steps blend each
// moved node, and the simulation only ever sees the exact transforms.

namespace {
bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// A turn of `degrees` about the up axis, at `x` along the ground.
void yaw_at(float degrees, float x, float m[12]) {
  const float r = degrees * 3.14159265f / 180.0f;
  const float c = std::cos(r), s = std::sin(r);
  const float rows[12] = {c, 0, -s, 0, 1, 0, s, 0, c, x, 0, 0};
  for (int i = 0; i < 12; ++i) m[i] = rows[i];
}

float* local_of(zcls::Node* node) { return static_cast<zcls::Object3d*>(node->data)->floats(0x30); }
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
  EXPECT(zcls::drawing_between_steps());
  EXPECT(camera_x(zoom) == 2.0f);
  zcls::interp::restore();
  EXPECT(!zcls::drawing_between_steps());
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
