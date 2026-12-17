#include "upgrades/clock/blend.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zutil/ztimer.h"

namespace fclock {

namespace {
// A node farther than this from where it was a step before jumped (placed, respawned): drawn where it is.
constexpr float kJump = 50.0f;

// A node's own place: an object3d's local matrix (data +0x30), a camera's matrix (+0x80, with +0x10 bit 1) or its
// place and euler angles (+0x14, +0x20; node_to_world 0x004ed280).
enum Kind { kNone, kMatrix, kEuler };
struct Pose {
  float* at = nullptr;
  Kind kind = kNone;
  int count() const { return kind == kMatrix ? 12 : 6; }
  const float* place(const float* v) const { return kind == kMatrix ? v + 9 : v; }
};
struct Slot {
  const zcls::Node* node = nullptr;
  uint32_t serial = 0;
  Kind kind = kNone;
  bool moved = false;
  float prev[12], cur[12];
};
struct Applied {
  zcls::Node* node;
  int count;
  float cur[12], drawn[12];
};
std::vector<Slot> g_slots;
std::vector<bool> g_free;  // the pool's free slots (its free list; the live bit is the world file's only)
std::vector<Applied> g_applied;
bool g_on = false;

Pose pose_of(zcls::Node* n) {
  if (!n->data) return {};
  if (n->cls() == 5) return {static_cast<zcls::Object3d*>(n->data)->floats(0x30), kMatrix};
  if (n->cls() != 1) return {};
  auto* c = static_cast<zcls::Camera*>(n->data);
  return c->get<uint32_t>(0x10) & 2 ? Pose{c->floats(0x80), kMatrix} : Pose{c->floats(0x14), kEuler};
}

// The lerp; euler angles the short way round.
float between(float a, float b, float t, bool angle) {
  float d = b - a;
  if (angle) {
    constexpr float kPi = 3.14159265f;
    while (d > kPi) d -= 2.0f * kPi;
    while (d < -kPi) d += 2.0f * kPi;
  }
  return d * t + a;
}

template <typename F> void each_node(F f) {
  zcls::NodePool& p = zcls::nodes();
  size_t i = 0;
  for (const auto& block : p.blocks)
    for (int32_t k = 0; k < p.block_size; ++k, ++i) f(i, &block[k]);
}
}  // namespace

void blend_snapshot() {
  zcls::NodePool& p = zcls::nodes();
  const size_t size = p.blocks.size() * static_cast<size_t>(p.block_size);
  g_slots.resize(size);
  g_free.assign(size, false);
  for (int32_t i = p.free_head, k = 0; i >= 0 && static_cast<size_t>(i) < size && k < p.capacity + 1; ++k) {
    g_free[static_cast<size_t>(i)] = true;
    i = static_cast<int32_t>(zcls::node_at(i)->link << 8) >> 8;  // as node_alloc 0x004eacd0 follows it
  }
  each_node([](size_t i, zcls::Node* n) {
    Slot& s = g_slots[i];
    const Pose p = g_free[i] ? Pose{} : pose_of(n);
    if (!p.at) {
      s.node = nullptr, s.moved = false;
      return;
    }
    const size_t bytes = sizeof(float) * static_cast<size_t>(p.count());
    if (s.node != n || s.serial != n->serial || s.kind != p.kind) {
      s.node = n, s.serial = n->serial, s.kind = p.kind, s.moved = false;
      std::memcpy(s.prev, p.at, bytes);
      std::memcpy(s.cur, p.at, bytes);
      return;
    }
    std::memcpy(s.prev, s.cur, bytes);
    std::memcpy(s.cur, p.at, bytes);
    const float *a = p.place(s.prev), *b = p.place(s.cur);
    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    s.moved = std::memcmp(s.prev, s.cur, bytes) != 0 && dx * dx + dy * dy + dz * dz < kJump * kJump;
  });
}

void blend_apply(float alpha) {
  g_applied.clear();
  g_on = true;
  ztimer::state().blend = alpha;
  if (alpha < 0.0f) return;
  each_node([alpha](size_t i, zcls::Node* n) {
    if (i >= g_slots.size()) return;
    const Slot& s = g_slots[i];
    if (!s.moved || s.node != n || s.serial != n->serial) return;
    const Pose p = pose_of(n);
    const int count = p.count();
    const size_t bytes = sizeof(float) * static_cast<size_t>(count);
    if (!p.at || p.kind != s.kind || std::memcmp(p.at, s.cur, bytes) != 0) return;  // changed since: as it is
    Applied a{n, count, {}, {}};
    std::memcpy(a.cur, p.at, bytes);
    for (int k = 0; k < count; ++k) a.drawn[k] = between(s.prev[k], s.cur[k], alpha, p.kind == kEuler && k >= 3);
    std::memcpy(p.at, a.drawn, bytes);
    zcls::node_mark_unk25(n);
    g_applied.push_back(a);
  });
}

void blend_restore() {
  for (const Applied& a : g_applied) {
    const Pose p = pose_of(a.node);
    const size_t bytes = sizeof(float) * static_cast<size_t>(a.count);
    if (!p.at || p.count() != a.count) continue;
    if (std::memcmp(p.at, a.drawn, bytes) == 0) std::memcpy(p.at, a.cur, bytes);
    zcls::node_mark_unk25(a.node);
  }
  g_applied.clear();
  g_on = false;
  ztimer::state().blend = -1.0f;
}

bool blend_applied() { return g_on; }

float* blend_hold(zcls::Node* n) {
  if (!g_on || !n) return nullptr;
  const Pose p = pose_of(n);
  if (!p.at) return nullptr;
  for (const Applied& a : g_applied)
    if (a.node == n) return p.at;
  Applied a{n, p.count(), {}, {}};
  const size_t bytes = sizeof(float) * static_cast<size_t>(a.count);
  std::memcpy(a.cur, p.at, bytes);
  std::memcpy(a.drawn, p.at, bytes);
  g_applied.push_back(a);
  return p.at;
}

void blend_held(zcls::Node* n) {
  const Pose p = pose_of(n);
  if (!p.at) return;
  for (Applied& a : g_applied)
    if (a.node == n) std::memcpy(a.drawn, p.at, sizeof(float) * static_cast<size_t>(a.count));
  zcls::node_mark_unk25(n);
}

void blend_forget() {
  g_slots.clear();
  g_applied.clear();
}

}  // namespace fclock
