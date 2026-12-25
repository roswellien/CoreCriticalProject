#include "mech3/missile_exhaust.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "gamez/zclass/class.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zeffect/zeff_anim_init.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_puff.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "gamez/zweapon/zwep_init.h"

namespace mech3 {
namespace {

// Model header offset of the vertex count (the same slot the October
// recompiled-host exhaust read as mesh +0x14).
constexpr int kModelVertexCount = 0x14;
// A rocket body is a handful of vertices; anything far larger is not one.
constexpr uint32_t kMaxBodyVertices = 4096;
// Shot node trees are shallow (shot node, pooled model, its parts).
constexpr int kMaxTreeDepth = 8;
constexpr std::size_t kMaxBodiesPerShot = 32;
// A rocket body is long and thin. An LRM shot's model also holds a round
// mesh about 1 m across (length 0.96, radius 0.48) that is not a body; the
// missile itself is 1.27 long with a radius of 0.06.
constexpr float kMinBodyLengthPerRadius = 4.0f;

// The body's extent in its own space. The rear of an original rocket model
// points along local +Z.
struct BodyBounds {
  float center_x = 0, center_y = 0;
  float min_z = 0, max_z = 0;
  float radius = 0;
};

bool body_bounds(const zmod::Model& model, BodyBounds& out) {
  const uint32_t count = model.count(kModelVertexCount);
  if (!model.vertices || count == 0 || count > kMaxBodyVertices) return false;
  float min_x = model.vertices[0], max_x = min_x;
  float min_y = model.vertices[1], max_y = min_y;
  float min_z = model.vertices[2], max_z = min_z;
  for (uint32_t i = 1; i < count; ++i) {
    const float* v = model.vertices + 3 * i;
    min_x = std::min(min_x, v[0]), max_x = std::max(max_x, v[0]);
    min_y = std::min(min_y, v[1]), max_y = std::max(max_y, v[1]);
    min_z = std::min(min_z, v[2]), max_z = std::max(max_z, v[2]);
  }
  out.center_x = 0.5f * (min_x + max_x);
  out.center_y = 0.5f * (min_y + max_y);
  out.min_z = min_z;
  out.max_z = max_z;
  out.radius = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const float dx = model.vertices[3 * i] - out.center_x;
    const float dy = model.vertices[3 * i + 1] - out.center_y;
    out.radius = std::max(out.radius, std::sqrt(dx * dx + dy * dy));
  }
  const float length = max_z - min_z;
  return length > 0 && length >= kMinBodyLengthPerRadius * out.radius;
}

// One record for a body: its nozzle (rear centre) and a point one body length
// behind it, taken to world space by the matrix on top of the stack, the
// body's world matrix (see collect_shot), so rotation and scale follow the
// body. The nodes' local matrices are the drawn pose only because this runs
// inside the world render, where zcls::interp has blended them for the frame
// (docs/fixed-step.md). Called outside a render, it gives the last step's pose.
bool body_exhaust(const BodyBounds& b, uint64_t id, platform::MissileExhaust& out) {
  const float length = b.max_z - b.min_z;
  float nozzle[3] = {b.center_x, b.center_y, b.max_z};
  float behind[3] = {b.center_x, b.center_y, b.max_z + length};
  zmth::transform_points(reinterpret_cast<zmth::Vec3*>(nozzle), 1);
  zmth::transform_points(reinterpret_cast<zmth::Vec3*>(behind), 1);
  const float axis[3] = {behind[0] - nozzle[0], behind[1] - nozzle[1], behind[2] - nozzle[2]};
  const float world_length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
  if (!(world_length > 1e-4f) || !std::isfinite(world_length)) return false;
  out.id = id;
  std::memcpy(out.nozzle, nozzle, sizeof nozzle);
  for (int i = 0; i < 3; ++i) out.axis[i] = axis[i] / world_length;
  out.length = world_length;
  out.radius = b.radius * (world_length / length);
  return true;
}

// The world render skips a node without this flag, and everything under it
// (render_object3d in camera.cpp).
constexpr uint32_t kNodeActive = 4;
// A node with one parent chain, whose world matrix may be cached (camera.cpp).
constexpr uint32_t kNodeTreeValid = 0x80000;

// Gives a child node its world matrix on top of the stack, the way the world
// render does (render_object3d and render_animate in camera.cpp), reading the
// node only: no flags or cached matrix change. An Object3d (unless its data
// flag 8 says it has no transform) uses its cached world matrix at +0x60 when
// it is tree-valid and the cache is clean (data flag 0x20 clear); zcls::interp
// blends that cache for the drawn frame separately from the local matrix, so
// it is the pose on screen. Otherwise, as for a FLYOUT model shared under
// several shots, its local matrix at +0x30 goes on top of the parent's. An
// animate node adds its matrix at +8 when its data +4 bit 2 is set. Other node
// classes add no transform.
void apply_node_transform(zcls::Node* node) {
  if (node->cls() == 5) {
    auto* d = static_cast<zcls::Object3d*>(node->data);
    const uint32_t data_flags = d->get<uint32_t>(0);
    if (data_flags & 8) return;
    const bool cached_world_clean = (node->flags() & kNodeTreeValid) && !(data_flags & 0x20);
    if (cached_world_clean)
      zmth::load(*reinterpret_cast<const zmth::Mat34*>(d->floats(0x60)));
    else
      zmth::multiply(*reinterpret_cast<const zmth::Mat34*>(d->floats(0x30)), 3);
  } else if (node->cls() == 8) {
    auto* d = static_cast<const uint8_t*>(node->data);
    if (d[4] & 4) zmth::multiply(*reinterpret_cast<const zmth::Mat34*>(d + 8), 3);
  }
}

// Walks a shot's tree with that shot's own matrices on the stack. A FLYOUT
// model without MODEL_ANIMATION is one node shared under every shot's node
// (zwep::pool_take), so it has several parents and node_to_world refuses it;
// carrying the matrix down from each shot places that model under each shot.
void collect_bodies(zcls::Node* node, int depth, uint64_t shot_id, std::size_t& bodies,
                    std::vector<platform::MissileExhaust>& out) {
  if (!node || depth > kMaxTreeDepth || bodies >= kMaxBodiesPerShot) return;
  if (!(node->flags() & kNodeActive)) return;
  BodyBounds bounds;
  if (node->model && body_bounds(*node->model, bounds)) {
    platform::MissileExhaust body;
    if (body_exhaust(bounds, (shot_id << 8) | bodies, body)) {
      out.push_back(body);
      ++bodies;
    }
  }
  for (int32_t i = 0; i < node->child_count() && node->children; ++i) {
    zcls::Node* child = node->children[i];
    if (!child) continue;
    zmth::Mat34 child_world;
    zmth::push_copy(&child_world);
    apply_node_transform(child);
    collect_bodies(child, depth + 1, shot_id, bodies, out);
    zmth::pop();
  }
}

// One shot: its node's world matrix (the shot node has the one parent the
// projectile system gives it), then its tree below.
void collect_shot(zcls::Node* shot_node, uint64_t shot_id, std::vector<platform::MissileExhaust>& out) {
  if (!shot_node) return;
  zmth::Mat34 shot_world;
  zmth::push(&shot_world);
  zmth::load_identity();
  if (zcls::node_to_world(shot_node, 1) == 0) {
    std::size_t bodies = 0;
    collect_bodies(shot_node, 0, shot_id, bodies, out);
  }
  zmth::pop();
}

// Flame size against the body (the October exhaust's proportions, tuned with
// the owner from captures): about four body lengths, a little over two body
// radii wide on each side, the glow half again as wide.
constexpr float kFlameLengthPerBody = 4.3f;
constexpr float kFlameHalfWidthPerRadius = 4.4f;
constexpr float kFlameMinHalfWidth = 0.2f;
constexpr float kGlowPerHalfWidth = 1.5f;
constexpr float kFlickerDepth = 0.075f;
constexpr float kFlickerRate = 89.0f;  // radians per second

}  // namespace

ViewVertex to_view(const FlameView& view, const float world[3], float u, float v) {
  const float* m = view.m;
  ViewVertex out;
  for (int c = 0; c < 3; ++c) out.p[c] = world[0] * m[c] + world[1] * m[3 + c] + world[2] * m[6 + c] + m[9 + c];
  out.u = u, out.v = v;
  return out;
}

// Cuts a quad at the near plane (Sutherland-Hodgman on one plane) and
// projects what is left; false when nothing is in front.
bool clip_and_project(const ViewVertex (&quad)[4], const FlameView& view, FlameFan& out) {
  ViewVertex kept[5];
  int count = 0;
  for (int i = 0; i < 4; ++i) {
    const ViewVertex& a = quad[i];
    const ViewVertex& b = quad[(i + 1) % 4];
    const bool a_in = a.p[2] >= view.near_plane, b_in = b.p[2] >= view.near_plane;
    if (a_in) kept[count++] = a;
    if (a_in != b_in) {
      const float t = (view.near_plane - a.p[2]) / (b.p[2] - a.p[2]);
      ViewVertex cut;
      for (int c = 0; c < 3; ++c) cut.p[c] = a.p[c] + t * (b.p[c] - a.p[c]);
      cut.p[2] = view.near_plane;
      cut.u = a.u + t * (b.u - a.u), cut.v = a.v + t * (b.v - a.v);
      kept[count++] = cut;
    }
  }
  if (count < 3) return false;
  out.count = count;
  for (int i = 0; i < count; ++i) {
    const float inv = 1.0f / kept[i].p[2];  // near / z, as the sprites' sz
    platform::TLVertex& t = out.v[i];
    t.sx = kept[i].p[0] * inv + view.cx;
    t.sy = kept[i].p[1] * inv + view.cy;
    t.sz = inv;
    t.rhw = inv;
    t.diffuse = 0xffffffffu;
    t.specular = 0xff000000u;  // no fog
    t.tu = kept[i].u, t.tv = kept[i].v;
  }
  return true;
}

FlameView current_flame_view() {
  // puff_draw's camera (gmod_puff.cpp): the view with the projection folded in.
  FlameView view;
  const float* camera = zmth::view().view.m;
  const zmth::Projection& projection = zmth::projection();
  for (int row = 0; row < 4; ++row) {
    view.m[3 * row] = camera[3 * row] * projection.fx_near;
    view.m[3 * row + 1] = camera[3 * row + 1] * projection.fy_near;
    view.m[3 * row + 2] = camera[3 * row + 2] * projection.inv_near;
  }
  view.cx = projection.cx, view.cy = projection.cy;
  view.fx_near = projection.fx_near, view.fy_near = projection.fy_near;
  view.near_plane = projection.near_z * projection.inv_near;
  view.z_scale = projection.inv_near;
  return view;
}

namespace {

void cross(const float a[3], const float b[3], float out[3]) {
  out[0] = a[1] * b[2] - a[2] * b[1];
  out[1] = a[2] * b[0] - a[0] * b[2];
  out[2] = a[0] * b[1] - a[1] * b[0];
}

bool normalize(float v[3]) {
  const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (!(length > 1e-6f)) return false;
  for (int c = 0; c < 3; ++c) v[c] /= length;
  return true;
}

thread_local const std::vector<ReplayRocket>* g_replay_rockets = nullptr;

bool animation_owns_puffer(const zeff::AnimDef* anim, const zmod::Puffer* puffer) {
  if (!anim || !anim->puffers) return false;
  // Ref 0 is the list's unused first entry (zeff_anim_puffer.cpp).
  for (int i = 1; i < anim->count(0x10c); ++i)
    if (anim->puffers[i].made == puffer) return true;
  return false;
}

}  // namespace

std::vector<FlameFan> flame_fans(const platform::MissileExhaust& body, const FlameView& view, float time) {
  std::vector<FlameFan> fans;
  const float phase = static_cast<float>(body.id % 997);
  const float flicker = 1.0f + kFlickerDepth * std::sin(time * kFlickerRate + phase);
  const float length = body.length * kFlameLengthPerBody * flicker;
  const float half_width = std::max(kFlameMinHalfWidth, body.radius * kFlameHalfWidthPerRadius);
  // Two directions across the axis for the crossed ribbons.
  const float up[3] = {0.0f, 1.0f, 0.0f}, east[3] = {1.0f, 0.0f, 0.0f};
  float side_a[3], side_b[3];
  cross(body.axis, up, side_a);
  if (!normalize(side_a)) {  // flying straight up or down
    cross(body.axis, east, side_a);
    if (!normalize(side_a)) return fans;
  }
  cross(body.axis, side_a, side_b);
  const float* n = body.nozzle;
  const float tail[3] = {n[0] + body.axis[0] * length, n[1] + body.axis[1] * length, n[2] + body.axis[2] * length};
  for (const float* side : {side_a, side_b}) {
    float corner[4][3];
    for (int c = 0; c < 3; ++c) {
      corner[0][c] = n[c] - side[c] * half_width;
      corner[1][c] = n[c] + side[c] * half_width;
      corner[2][c] = tail[c] + side[c] * half_width;
      corner[3][c] = tail[c] - side[c] * half_width;
    }
    const ViewVertex quad[4] = {to_view(view, corner[0], 0, 0), to_view(view, corner[1], 1, 0),
                                to_view(view, corner[2], 1, 1), to_view(view, corner[3], 0, 1)};
    FlameFan fan;
    if (clip_and_project(quad, view, fan)) fans.push_back(fan);
  }
  // The glow: a square facing the camera, built in view space around the nozzle.
  const ViewVertex centre = to_view(view, n, 0, 0);
  const float glow = half_width * kGlowPerHalfWidth;
  const float gx = glow * view.fx_near, gy = glow * view.fy_near;
  const float dx[4] = {-gx, gx, gx, -gx}, dy[4] = {-gy, -gy, gy, gy};
  const float gu[4] = {0, 1, 1, 0}, gv[4] = {0, 0, 1, 1};
  ViewVertex quad[4];
  for (int i = 0; i < 4; ++i) {
    quad[i] = centre;
    quad[i].p[0] += dx[i], quad[i].p[1] += dy[i];
    quad[i].u = kFlameGlowU + gu[i], quad[i].v = gv[i];
  }
  FlameFan fan;
  if (clip_and_project(quad, view, fan)) fans.push_back(fan);
  return fans;
}

bool is_rocket_key(const char* key) {
  if (!key) return false;
  static const char* const kRocketKeys[] = {
      "LRM5", "LRM10", "LRM15", "LRM20", "SRM2", "SRM4", "SRM6", "StreakSRM2", "StreakSRM4",
      "StreakSRM6", "NARC", "TAG_MISSILE", "LRM_BG"};
  for (const char* rocket : kRocketKeys)
    if (std::strcmp(key, rocket) == 0) return true;
  return false;
}

void set_replay_rockets(const std::vector<ReplayRocket>* rockets) {
  g_replay_rockets = rockets;
}

void clear_replay_rockets(const std::vector<ReplayRocket>& owner) {
  if (g_replay_rockets == &owner) g_replay_rockets = nullptr;
}

void collect_missile_exhausts(std::vector<platform::MissileExhaust>& out) {
  out.clear();
  if (g_replay_rockets) {
    for (const ReplayRocket& rocket : *g_replay_rockets)
      collect_shot(rocket.node, rocket.shot_id, out);
    return;
  }
  zwep::State& weapons = zwep::state();
  if (weapons.pool.empty()) return;
  for (zwep::WeaponDef& def : weapons.defs) {
    if (!is_rocket_key(def.key)) continue;
    for (zwep::Projectile* shot = def.active; shot; shot = shot->next) {
      if (shot->state != 1) continue;  // 0: being removed, 2: a dormant mine
      // The pool slot names the shot; the renderer keeps ids stable over frames.
      const uint64_t shot_id = static_cast<uint64_t>(shot - weapons.pool.data()) + 1;
      collect_shot(static_cast<zcls::Node*>(shot->node), shot_id, out);
    }
  }
}

uint8_t classify_puffer(const zmod::Puffer* puffer) {
  const platform::Render3D* renderer = zvid::render3d();
  if (!puffer || !renderer || !renderer->wants_missile_exhaust()) return zmod::kPuffTagNone;
  if (g_replay_rockets) {
    for (const ReplayRocket& rocket : *g_replay_rockets) {
      for (const zeff::AnimDef* anim : {rocket.flyout_anim, rocket.attached_anim, rocket.model_anim})
        if (animation_owns_puffer(anim, puffer)) return zmod::kPuffTagMissileTrail;
    }
    return zmod::kPuffTagNone;
  }
  for (zwep::WeaponDef& def : zwep::state().defs) {
    if (!is_rocket_key(def.key)) continue;
    for (zwep::Projectile* shot = def.active; shot; shot = shot->next) {
      if (shot->state != 1) continue;
      for (zwep::Handle handle : {shot->flyout_anim, shot->flyout_attached, shot->model_anim}) {
        if (animation_owns_puffer(static_cast<const zeff::AnimDef*>(handle), puffer))
          return zmod::kPuffTagMissileTrail;
      }
    }
  }
  return zmod::kPuffTagNone;
}

namespace {
// The exhaust is ours, not the original game's: whatever floating-point flags
// its arithmetic raises are put back before the game's render carries on
// (the same guard as gmod_geometry.cpp's PreserveFloat).
class PreserveFloat {
 public:
  PreserveFloat() {
    if (std::fegetenv(&saved_) != 0) throw std::runtime_error("Cannot preserve missile exhaust FP state");
  }
  ~PreserveFloat() { std::fesetenv(&saved_); }
  PreserveFloat(const PreserveFloat&) = delete;
  PreserveFloat& operator=(const PreserveFloat&) = delete;

 private:
  std::fenv_t saved_;
};
}  // namespace

void draw_missile_exhausts() {
  platform::Render3D* renderer = zvid::render3d();
  if (!renderer || !renderer->wants_missile_exhaust()) return;
  const PreserveFloat preserve_float;
  static std::vector<platform::MissileExhaust> bodies;
  collect_missile_exhausts(bodies);
  if (!bodies.empty()) {
    const FlameView view = current_flame_view();
    platform::EffectSprite effect;
    effect.kind = platform::EffectSpriteKind::MissileExhaust;
    const zvid::EffectSpriteScope label(effect);
    const float time = ztimer::state().total_scaled;
    for (const platform::MissileExhaust& body : bodies) {
      for (const FlameFan& fan : flame_fans(body, view, time)) {
        constexpr int32_t kFan = 6;  // D3DPT_TRIANGLEFAN
        // Untextured: the renderer draws the flame from the UVs alone. The
        // queue is full only when the original's smoke already filled it.
        zvid::TLVertex* dst = zvid::queue_transparent(kFan, fan.count, nullptr);
        if (!dst) break;
        std::memcpy(dst, fan.v, sizeof(platform::TLVertex) * fan.count);
      }
    }
  }
  // Bind the view being drawn, so the renderer can tell the zoom view's list
  // from the main view's (only the main view feeds the nozzle lights).
  const zvid::ProducerBindingScope producer_view(renderer);
  renderer->missile_exhausts(bodies.data(), bodies.size());
}

}  // namespace mech3
