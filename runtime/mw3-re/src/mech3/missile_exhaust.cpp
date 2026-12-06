#include "mech3/missile_exhaust.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "gamez/zclass/class.h"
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
  return max_z > min_z;
}

// One record for a body: its nozzle (rear centre) and a point one body length
// behind it, both taken to world space with the node's drawn matrix, so
// rotation and scale follow the body as it is drawn.
bool body_exhaust(zcls::Node* node, const BodyBounds& b, uint64_t id, platform::MissileExhaust& out) {
  const float length = b.max_z - b.min_z;
  float nozzle[3] = {b.center_x, b.center_y, b.max_z};
  float behind[3] = {b.center_x, b.center_y, b.max_z + length};
  // node_world_point gives the node's own position for a zero point.
  if (zcls::node_world_point(node, nozzle) != 0 || zcls::node_world_point(node, behind) != 0) return false;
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

void collect_bodies(zcls::Node* node, int depth, uint64_t shot_id, std::size_t& bodies,
                    std::vector<platform::MissileExhaust>& out) {
  if (!node || depth > kMaxTreeDepth || bodies >= kMaxBodiesPerShot) return;
  BodyBounds bounds;
  if (node->model && body_bounds(*node->model, bounds)) {
    platform::MissileExhaust body;
    if (body_exhaust(node, bounds, (shot_id << 8) | bodies, body)) {
      out.push_back(body);
      ++bodies;
    }
  }
  for (int32_t i = 0; i < node->child_count() && node->children; ++i)
    collect_bodies(node->children[i], depth + 1, shot_id, bodies, out);
}

}  // namespace

bool is_rocket_key(const char* key) {
  if (!key) return false;
  static const char* const kRocketKeys[] = {
      "LRM5", "LRM10", "LRM15", "LRM20", "SRM2", "SRM4", "SRM6", "StreakSRM2", "StreakSRM4",
      "StreakSRM6", "NARC", "TAG_MISSILE", "LRM_BG"};
  for (const char* rocket : kRocketKeys)
    if (std::strcmp(key, rocket) == 0) return true;
  return false;
}

void collect_missile_exhausts(std::vector<platform::MissileExhaust>& out) {
  out.clear();
  zwep::State& weapons = zwep::state();
  if (weapons.pool.empty()) return;
  for (zwep::WeaponDef& def : weapons.defs) {
    if (!is_rocket_key(def.key)) continue;
    for (zwep::Projectile* shot = def.active; shot; shot = shot->next) {
      if (shot->state != 1) continue;  // 0: being removed, 2: a dormant mine
      // The pool slot names the shot; the renderer keeps ids stable over frames.
      const uint64_t shot_id = static_cast<uint64_t>(shot - weapons.pool.data()) + 1;
      std::size_t bodies = 0;
      collect_bodies(static_cast<zcls::Node*>(shot->node), 0, shot_id, bodies, out);
    }
  }
}

uint8_t classify_puffer(const zmod::Puffer* puffer) {
  const platform::Render3D* renderer = zvid::render3d();
  if (!puffer || !renderer || !renderer->wants_missile_exhaust()) return zmod::kPuffTagNone;
  for (zwep::WeaponDef& def : zwep::state().defs) {
    if (!is_rocket_key(def.key)) continue;
    for (zwep::Projectile* shot = def.active; shot; shot = shot->next) {
      if (shot->state != 1) continue;
      for (zwep::Handle handle : {shot->flyout_anim, shot->flyout_attached, shot->model_anim}) {
        const auto* anim = static_cast<const zeff::AnimDef*>(handle);
        if (!anim || !anim->puffers) continue;
        // Ref 0 is the list's unused first entry (zeff_anim_puffer.cpp).
        for (int i = 1; i < anim->count(0x10c); ++i)
          if (anim->puffers[i].made == puffer) return zmod::kPuffTagMissileTrail;
      }
    }
  }
  return zmod::kPuffTagNone;
}

}  // namespace mech3
