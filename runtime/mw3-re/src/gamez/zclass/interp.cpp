#include "gamez/zclass/interp.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include "gamez/zclass/camera.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_di.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zrender/zrndr_fog.h"

namespace zcls::interp {

namespace {
// Object3d data (docs/zclass-world.md): +0x00 flags, +0x30 the local 3x4,
// +0x60 the cached world 3x4, stale while flag 0x20 is set.
constexpr int kFlagsOffset = 0x00;
constexpr int kLocalOffset = 0x30;
constexpr int kWorldOffset = 0x60;
constexpr uint32_t kWorldStale = 0x20;
// Node flag: in the world tree, so node_to_world keeps its cache (0x004ed280).
constexpr uint32_t kInWorldTree = 0x80000;
constexpr uint32_t kActive = 4;
// Node flag 0x2000000 (mech3ax UNK25): set on a node and its subtree when it
// moves (0x004fb600, node_mark_unk25), which skips a child that still has it;
// every renderer clears it on the nodes it walks, as do the line queries. The
// original's one draw after each frame cleared it, so each frame's moves marked
// the children again; here each step clears it (settle_world_caches) and
// `restore` gives back the marks as found, so how many frames are drawn
// between two steps (none below 30 fps) never changes what a move marks.
constexpr uint32_t kChangedMark = 0x2000000;
constexpr std::size_t kMatrixBytes = 12 * sizeof(float);

struct Transforms {
  float local[12];
  float world[12];
  bool world_valid;
  // The node's active flag (node flags bit 4): false while it is hidden.
  bool shown;
};

struct Record {
  Transforms previous;
  Transforms current;
  bool has_previous = false;
  bool was_under_hidden_parent = false;
  // Set by apply when this node was drawn blended, until restore.
  bool blended = false;
  unsigned pass = 0;  // the record() pass that last found this node on list 6
};

std::unordered_map<const Node*, Record> g_records;
unsigned g_pass = 0;
// Every node as the draw found it: its local transform, its cached world
// matrix and whether that was stale. The draw rebuilds world caches from the
// (blended) chain, of nodes apply did not blend too (a turret whose hull
// moved); restore puts each back as it was, so the simulation never reads one.
struct BeforeDraw {
  // Written on purpose, and empty: apply() makes one of these for every live node in every
  // drawn frame (5,600 in c2m1) and fills each field it later reads. Without this the
  // compiler cleared all 156 bytes first, which cost about 4% of the main thread's time.
  // applied_local stays unset unless `blended` is true, and is only read then.
  BeforeDraw() {}
  Node* node;
  uint32_t data_flags;  // the object3d data's flags word (+0x00, the stale flag among them) as found
  bool blended = false;  // apply wrote applied_local (and maybe the cache)
  float local[12];
  float world[12];
  // What apply wrote. The draw itself may move a node (a camera, for one);
  // restore puts back only what still holds apply's blend.
  float applied_local[12];
};
std::vector<BeforeDraw> g_before_draw;
// The records in list 6's order at the last record(): record and apply walk
// the list in that order, so the i-th live object3d's record is found here
// without a map lookup while the list has not changed (5,600 nodes in c2m1).
// Emptied when a record goes (forget), as a freed node's address may come back.
struct OrderedNode {
  const Node* node;
  Record* record;
  const void* data;  // the node's data at that record(); only to load it early
};
std::vector<OrderedNode> g_order;

// Nodes, their data and their records lie all over memory, so record, apply and restore would
// spend most of their time waiting for each node to arrive. Instead they ask for the one this
// many places ahead. Of 6, 12 and 24, 12 and 24 were the fastest (measured with 5,600 nodes).
constexpr std::size_t kNodesAhead = 12;

// Asks the processor to have this memory at hand soon. Only a hint: it reads nothing, and an
// address that has since been freed does no harm.
void load_early(const void* start, std::size_t bytes) {
  // Memory arrives in whole lines. The start need not be on the edge of one, so go by lines.
  constexpr std::uintptr_t kCacheLine = 64;
  const std::uintptr_t first = reinterpret_cast<std::uintptr_t>(start);
  const std::uintptr_t end = first + bytes;
  for (std::uintptr_t line = first - first % kCacheLine; line < end; line += kCacheLine) {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(reinterpret_cast<const void*>(line));
#endif
  }
}

void load_node_early(const OrderedNode& later) {
  constexpr std::size_t kNodeFields = 0x40;     // class, flags and sphere flag
  constexpr std::size_t kTransformsEnd = 0x90;  // of the object3d data: flags, local, world
  load_early(later.node, kNodeFields);
  load_early(&later.node->data, sizeof later.node->data);
  load_early(later.data, kTransformsEnd);
}

// For record and apply, which are about to handle the i-th live object3d.
void load_ahead_with_record(std::size_t i) {
  if (i + kNodesAhead >= g_order.size()) return;
  const OrderedNode& later = g_order[i + kNodesAhead];
  load_node_early(later);
  load_early(later.record, sizeof *later.record);
}

// The record of the i-th live object3d on list 6 (record's order), else from
// the map; null for a node with none.
Record* find_record(const Node* node, std::size_t i) {
  if (i < g_order.size() && g_order[i].node == node) return g_order[i].record;
  auto found = g_records.find(node);
  return found == g_records.end() ? nullptr : &found->second;
}

// Cameras (class 1) are placed in the world each step on their own (the
// player's view: PlayerView::place, a position at data +0x14 and angles at
// +0x20), not through an object3d's transform, so they are blended here too:
// set through their setters (0x004f36b0, 0x004f3870), as the game moves them.
// Unblended, the view moved in 30 Hz jumps at any frame rate while the cockpit
// in front of it was blended. A camera given a whole matrix (+0x10 bit 1) is
// drawn as it is.
constexpr int kCameraFlags = 0x10;
constexpr int kCameraPosition = 0x14;
constexpr int kCameraAngles = 0x20;
constexpr uint32_t kCameraGivenMatrix = 2;
// A turn past this in one step is a cut (a new view mode), drawn where it is.
constexpr float kCameraSnapAngle = 1.5707964f;

struct CameraPose {
  float position[3];
  float angles[3];
};
struct CameraRecord {
  // Host-only provenance: skipped blends are cuts even if several monitor
  // frames are drawn before the next simulation record.
  std::uint64_t history_epoch = 1;
  CameraPose previous;
  CameraPose current;
  CameraPose applied;  // what apply set; restore puts back only what still holds it
  bool has_previous = false;
  bool blended = false;
  unsigned pass = 0;
};
std::unordered_map<const Node*, CameraRecord> g_cameras;
std::vector<Node*> g_blended_cameras;
bool g_camera_history_enabled = false;
// Process-wide monotonic epoch for enabled camera history incarnations and cuts.
// Never reset in clear()/forget() so reused node/data slots cannot collide.
std::uint64_t g_next_camera_history_epoch = 1;

std::uint64_t next_camera_history_epoch() noexcept {
  return ++g_next_camera_history_epoch;
}

#if defined(_MSC_VER)
#define MW3_INTERP_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define MW3_INTERP_NOINLINE __attribute__((noinline))
#else
#define MW3_INTERP_NOINLINE
#endif

bool is_live_camera(const Node* node) { return node && node->cls() == 1 && node->data; }

// False for a camera given a whole matrix.
bool read_camera(Node* node, CameraPose* out) {
  const auto* d = static_cast<const Camera*>(node->data);
  if (d->get<uint32_t>(kCameraFlags) & kCameraGivenMatrix) return false;
  for (int i = 0; i < 3; ++i) {
    out->position[i] = d->get<float>(kCameraPosition + 4 * i);
    out->angles[i] = d->get<float>(kCameraAngles + 4 * i);
  }
  return true;
}

bool same_pose(const CameraPose& a, const CameraPose& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

void set_camera(Node* node, const CameraPose& p) {
  camera_set_rotation(node, p.angles[0], p.angles[1], p.angles[2]);
  camera_set_position(node, p.position[0], p.position[1], p.position[2]);
}

// The short way from one angle to another, in -pi..pi.
float angle_step(float from, float to) {
  constexpr float kTurn = 6.2831853f;
  return std::remainder(to - from, kTurn);
}

#if defined(_MSC_VER)
#pragma fenv_access(on)
#elif defined(__clang__)
#pragma STDC FENV_ACCESS ON
#endif

// Non-inlined so host cut arithmetic cannot be reordered past feholdexcept/fesetenv.
MW3_INTERP_NOINLINE bool camera_cut_arithmetic(const CameraPose& from,
                                               const CameraPose& to) noexcept {
  constexpr float kTurn = 6.2831853f;
  const float dx = to.position[0] - from.position[0];
  const float dy = to.position[1] - from.position[1];
  const float dz = to.position[2] - from.position[2];
  const float moved = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (moved > kSnapDistance) return true;
  for (int i = 0; i < 3; ++i) {
    if (std::fabs(std::remainder(to.angles[i] - from.angles[i], kTurn)) > kCameraSnapAngle)
      return true;
  }
  return false;
}

// Host-only cut detection matching apply_camera's snap thresholds. Checked once
// per simulation step in record_camera so high-refresh redraws of a cut step do
// not bump history_epoch on every draw, and undrawn intermediate cut steps are
// never missed.
bool is_camera_cut(const CameraPose& from, const CameraPose& to) noexcept {
  if (same_pose(from, to)) return false;
  // Recording runs on the simulation thread. Hold exceptions and restore the
  // saved environment so host cut arithmetic never alters guest FP flags,
  // masks, or rounding mode; if saving fails, never call fesetenv on
  // uninitialized state and report a conservative cut without throwing.
  std::fenv_t saved;
  if (std::feholdexcept(&saved) != 0) return true;
  const bool cut = camera_cut_arithmetic(from, to);
  std::fesetenv(&saved);
  return cut;
}

#if defined(_MSC_VER)
#pragma fenv_access(off)
#elif defined(__clang__)
#pragma STDC FENV_ACCESS OFF
#endif

void record_camera(Node* node) {
  CameraPose now;
  if (!read_camera(node, &now)) {
    g_cameras.erase(node);
    return;
  }
  // try_emplace avoids per-frame node allocation on existing keys (unlike
  // emplace, which may allocate and discard a node before checking presence).
  auto [it, inserted] = g_cameras.try_emplace(node);
  CameraRecord& r = it->second;
  if (inserted && g_camera_history_enabled)
    r.history_epoch = next_camera_history_epoch();
  r.pass = g_pass;
  r.previous = (r.blended || !r.has_previous) ? now : r.current;
  r.current = now;
  if (g_camera_history_enabled && is_camera_cut(r.previous, r.current))
    r.history_epoch = next_camera_history_epoch();
  r.has_previous = true;
  r.blended = false;
}

void apply_camera(Node* node, float alpha) {
  auto found = g_cameras.find(node);
  if (found == g_cameras.end()) return;
  CameraRecord& r = found->second;
  CameraPose now;
  if (!r.has_previous || !read_camera(node, &now)) return;
  if (!same_pose(now, r.current)) {  // moved outside a step: drawn as it is
    // Debug and arena cameras moved during a draw keep their pose across
    // restore_cameras(), so the next draw hits this mismatch and performs a
    // conservative once-per-step history reset until the following record().
    if (g_camera_history_enabled)
      r.history_epoch = next_camera_history_epoch();
    r.has_previous = false;
    return;
  }
  if (same_pose(r.previous, r.current)) return;
  const float* a = r.previous.position;
  const float* b = r.current.position;
  const float moved = std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) + (b[2] - a[2]) * (b[2] - a[2]));
  if (moved > kSnapDistance) return;
  CameraPose blend;
  for (int i = 0; i < 3; ++i) {
    const float turn = angle_step(r.previous.angles[i], r.current.angles[i]);
    if (std::fabs(turn) > kCameraSnapAngle) return;
    blend.angles[i] = r.previous.angles[i] + turn * alpha;
    blend.position[i] = a[i] + (b[i] - a[i]) * alpha;
  }
  set_camera(node, blend);
  read_camera(node, &r.applied);
  r.blended = true;
  g_blended_cameras.push_back(node);
}

// Every camera as the draw found it, its whole data: the draw derives from its
// place its matrices, world position (+0x2c) and zone list (+0x1e4), which the
// simulation reads (the weapons' casts, the turrets); restore puts it all
// back. Each step's camera_prepare works them out from the exact place.
struct CameraBefore {
  Node* node;
  bool posed;          // a camera placed by position and angles (not a whole matrix)
  CameraPose left;     // as apply left it: its blend, or as found
  uint8_t data[sizeof(Camera::raw)];
};
std::vector<CameraBefore> g_cameras_before;
// The nodes that follow a camera, moved by the draw (horizon_follow, the
// camera's +0x08 and +0x0c): put back as they were too.
std::vector<Node*> g_followers;
uint8_t g_zones_before[4];  // the zone list the weapons' casts read (zmod::zones)
// The cameras the last mission frame drew (render_world's, in its order),
// taken at `restore`: what each step prepares. Kept apart from
// rendered_cameras, which a pause menu's own drawing may add to.
std::vector<Node*> g_drawn_cameras;
StepCamera g_step_camera;
// The step camera the last step placed, or null (#715). While the zoom window is
// shut the camera keeps its old pose, which `record` still takes each step; the
// first step that places it again is a cut, not a move to blend across. Kept as
// the camera, not a flag: when the view moves to another mech whose window is
// open, its camera is a different one, so that is a cut too.
Node* g_step_camera_placed_last = nullptr;
// The nodes that had kChangedMark when the draw began.
std::vector<Node*> g_marked;

Node* step_camera() { return g_step_camera.camera ? g_step_camera.camera() : nullptr; }

// Node +0x2c bit 0: the bounding sphere (+0x64..+0x70) is out of date, so the
// next renderer to walk the node works it out again and clears the bit. A node
// drawn at a blended place gets it before and after each draw: every draw
// between two steps then culls it with a sphere from its own place, and the
// first draw once it stops moving with one from its exact place.
constexpr int kBoundsFlagsOffset = 0x2c;
constexpr uint32_t kSphereStale = 1;
void mark_sphere_stale(Node* node) {
  node->put<uint32_t>(kBoundsFlagsOffset, node->get<uint32_t>(kBoundsFlagsOffset) | kSphereStale);
}

bool on_camera_list(const Node* node) {
  for (ListItem* item = list_head(kCameras); item; item = item->next)
    if (item->node == node) return true;
  return false;
}

void keep_camera(Node* node) {
  auto* d = static_cast<Camera*>(node->data);
  CameraBefore& c = g_cameras_before.emplace_back();
  c.node = node;
  std::memcpy(c.data, d->raw, sizeof c.data);
  for (Node* follower : {d->nodes[2], d->nodes[3]})
    if (follower) g_followers.push_back(follower);
}

void restore_cameras() {
  for (Node* node : g_blended_cameras) {
    auto found = g_cameras.find(node);
    if (found != g_cameras.end()) found->second.blended = false;
  }
  g_blended_cameras.clear();
  Node* const steps_place = step_camera();
  for (const CameraBefore& c : g_cameras_before) {
    if (!is_live_camera(c.node)) continue;
    // Placed again during the draw (a HUD view, the debug or arena camera):
    // its new place and what was worked out from it stand, unless the steps
    // place it themselves (the zoom window's, set_step_camera), even on the
    // first draw that shows it.
    CameraPose now;
    const bool placed_by_draw = c.posed && read_camera(c.node, &now) && !same_pose(now, c.left);
    if (placed_by_draw && c.node != steps_place) continue;
    std::memcpy(static_cast<Camera*>(c.node->data)->raw, c.data, sizeof c.data);
  }
  g_cameras_before.clear();
  std::memcpy(zmod::zones().list, g_zones_before, sizeof g_zones_before);
  g_drawn_cameras = rendered_cameras();
}

Object3d* object_data(Node* node) { return static_cast<Object3d*>(node->data); }

// Records are only made from list 6 (every node made and not yet freed) and
// dropped when a slot is freed, so a recorded node is live; this checks the class.
bool is_live_object3d(const Node* node) { return node && node->cls() == 5 && node->data; }

bool hidden_by_ancestor(const Node* node) {
  const Node* current = node;
  for (int i = 0; i < 64 && current != nullptr; ++i) {
    if (current->parent_count() != 1) break;
    current = current->parents[0];
    if (is_live_object3d(current) && !(current->flags() & kActive)) {
      return true;
    }
  }
  return false;
}

Transforms read_transforms(Node* node) {
  Object3d* data = object_data(node);
  Transforms t;
  std::memcpy(t.local, data->floats(kLocalOffset), kMatrixBytes);
  std::memcpy(t.world, data->floats(kWorldOffset), kMatrixBytes);
  t.world_valid = (data->get<uint32_t>(kFlagsOffset) & kWorldStale) == 0;
  t.shown = (node->flags() & kActive) != 0;
  return t;
}

// The nodes under a node shown again were not drawn while it was hidden
// either, though their own active flag never changed. What a beam draws is
// its FLYOUT model under the segment node; a child in the world tree is drawn
// from its cached world matrix, which would still blend from the last shot.
// So their records, all taken this pass, start at this step too.
void start_subtree_at_current(const Node* node) {
  for (int32_t i = 0; i < node->child_count(); ++i) {
    const Node* child = node->children[i];
    if (!child) continue;
    auto found = g_records.find(child);
    if (found != g_records.end()) found->second.previous = found->second.current;
    start_subtree_at_current(child);
  }
}

// The same bytes, as memcmp would say. Written out because the compiler makes a library call of
// that memcmp, and this runs several times for every node in every drawn frame.
bool same_matrix(const float a[12], const float b[12]) {
  constexpr int kWords = kMatrixBytes / sizeof(uint64_t);
  uint64_t words_a[kWords], words_b[kWords];
  std::memcpy(words_a, a, kMatrixBytes);
  std::memcpy(words_b, b, kMatrixBytes);
  uint64_t differing_bits = 0;
  for (int i = 0; i < kWords; ++i) differing_bits |= words_a[i] ^ words_b[i];
  return differing_bits == 0;
}

float distance(const float a[12], const float b[12]) {
  const float dx = a[9] - b[9], dy = a[10] - b[10], dz = a[11] - b[11];
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// A rotation matrix's rows to a quaternion (w, x, y, z), Shepperd's method.
void quaternion_of(const float r[9], float q[4]) {
  const float trace = r[0] + r[4] + r[8];
  if (trace > 0.0f) {
    const float s = std::sqrt(trace + 1.0f) * 2.0f;
    q[0] = 0.25f * s, q[1] = (r[5] - r[7]) / s, q[2] = (r[6] - r[2]) / s, q[3] = (r[1] - r[3]) / s;
  } else if (r[0] > r[4] && r[0] > r[8]) {
    const float s = std::sqrt(1.0f + r[0] - r[4] - r[8]) * 2.0f;
    q[0] = (r[5] - r[7]) / s, q[1] = 0.25f * s, q[2] = (r[3] + r[1]) / s, q[3] = (r[6] + r[2]) / s;
  } else if (r[4] > r[8]) {
    const float s = std::sqrt(1.0f + r[4] - r[0] - r[8]) * 2.0f;
    q[0] = (r[6] - r[2]) / s, q[1] = (r[3] + r[1]) / s, q[2] = 0.25f * s, q[3] = (r[7] + r[5]) / s;
  } else {
    const float s = std::sqrt(1.0f + r[8] - r[0] - r[4]) * 2.0f;
    q[0] = (r[1] - r[3]) / s, q[1] = (r[6] + r[2]) / s, q[2] = (r[7] + r[5]) / s, q[3] = 0.25f * s;
  }
}

// The inverse of quaternion_of: a unit quaternion to the matrix's rows.
void rows_of(const float q[4], float r[9]) {
  const float w = q[0], x = q[1], y = q[2], z = q[3];
  r[0] = 1 - 2 * (y * y + z * z), r[1] = 2 * (x * y + w * z), r[2] = 2 * (x * z - w * y);
  r[3] = 2 * (x * y - w * z), r[4] = 1 - 2 * (x * x + z * z), r[5] = 2 * (y * z + w * x);
  r[6] = 2 * (x * z + w * y), r[7] = 2 * (y * z - w * x), r[8] = 1 - 2 * (x * x + y * y);
}

void slerp(const float a[4], const float b[4], float t, float out[4]) {
  float to[4] = {b[0], b[1], b[2], b[3]};
  float cosine = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  if (cosine < 0.0f) {  // the short way round
    cosine = -cosine;
    for (float& c : to) c = -c;
  }
  float wa = 1.0f - t, wb = t;
  if (cosine < 0.9995f) {
    const float angle = std::acos(cosine);
    const float sine = std::sin(angle);
    wa = std::sin((1.0f - t) * angle) / sine;
    wb = std::sin(t * angle) / sine;
  }
  float length = 0.0f;
  for (int i = 0; i < 4; ++i) out[i] = wa * a[i] + wb * to[i], length += out[i] * out[i];
  length = std::sqrt(length);
  if (length > 0.0f)
    for (int i = 0; i < 4; ++i) out[i] /= length;
}
}  // namespace

void blend_matrix(const float from[12], const float to[12], float t, float out[12]) {
  // Each row's length is that axis's scale; the rotation is blended on the unit rows.
  float unit_from[9], unit_to[9], scale_from[3], scale_to[3];
  bool flattened = false;  // a row of zero length at either end: no rotation to blend
  for (int row = 0; row < 3; ++row) {
    const float* a = from + 3 * row;
    const float* b = to + 3 * row;
    scale_from[row] = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    scale_to[row] = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    flattened = flattened || !(scale_from[row] > 0.0f) || !(scale_to[row] > 0.0f);
    for (int c = 0; c < 3; ++c) {
      unit_from[3 * row + c] = scale_from[row] > 0.0f ? a[c] / scale_from[row] : 0.0f;
      unit_to[3 * row + c] = scale_to[row] > 0.0f ? b[c] / scale_to[row] : 0.0f;
    }
  }
  // A node scaled to nothing (hidden, or grown from 0 by an effect animation)
  // has no rotation to take a quaternion of: drawn with the newer rows.
  if (flattened) {
    for (int c = 0; c < 9; ++c) out[c] = to[c];
    for (int c = 9; c < 12; ++c) out[c] = from[c] + (to[c] - from[c]) * t;
    return;
  }
  float quaternion_from[4], quaternion_to[4], quaternion[4], rows[9];
  quaternion_of(unit_from, quaternion_from);
  quaternion_of(unit_to, quaternion_to);
  slerp(quaternion_from, quaternion_to, t, quaternion);
  rows_of(quaternion, rows);
  for (int row = 0; row < 3; ++row) {
    const float scale = scale_from[row] + (scale_to[row] - scale_from[row]) * t;
    for (int c = 0; c < 3; ++c) out[3 * row + c] = rows[3 * row + c] * scale;
  }
  for (int c = 9; c < 12; ++c) out[c] = from[c] + (to[c] - from[c]) * t;
}

void record() {
  // List 6 holds every node made and not yet freed; a removed item keeps its
  // place with no node until the list is purged. A record whose node is no
  // longer on it is dropped: a whole scene can go without node_slot_free (a
  // mission's pools reset), and its node addresses may be handed out again.
  ++g_pass;
  std::vector<OrderedNode> order;
  order.reserve(g_order.size());
  std::vector<const Node*> shown_again_nodes;
  for (ListItem* item = list_head(kAllNodes); item; item = item->next) {
    Node* node = item->node;
    if (is_live_camera(node)) {
      record_camera(node);
      continue;
    }
    if (!is_live_object3d(node)) continue;
    load_ahead_with_record(order.size());
    Record* known = find_record(node, order.size());
    Record& r = known ? *known : g_records[node];
    order.push_back({node, &r, node->data});
    r.pass = g_pass;
    const Transforms now = read_transforms(node);
    // A hidden node keeps the transform it was hidden with, and the game may
    // show it again somewhere else: a weapon's beam keeps its segment nodes
    // between shots and only hides them (zwep_beam's beam_stop), so the next
    // shot would be drawn sweeping in from where the last one ended (#954).
    const bool shown_again = r.has_previous && !r.current.shown && now.shown;
    // A child can leave the hidden subtree before it reappears.
    const bool hidden = hidden_by_ancestor(node);
    const bool left_hidden_parent =
        r.has_previous && r.was_under_hidden_parent && !hidden && now.shown;
    r.was_under_hidden_parent = hidden;
    if (r.blended || !r.has_previous || shown_again || left_hidden_parent) {
      // A first record (or one left over from an unfinished draw, or a node
      // shown again since the last step): both ends are now.
      r.previous = now;
    } else {
      r.previous = r.current;
    }
    r.current = now;
    r.has_previous = true;
    r.blended = false;
    if (shown_again) shown_again_nodes.push_back(node);
  }
  // After the walk: list 6 need not list a child after its parent.
  for (const Node* node : shown_again_nodes) start_subtree_at_current(node);
  if (g_records.size() != order.size())
    for (auto it = g_records.begin(); it != g_records.end();) {
      if (it->second.pass != g_pass) it = g_records.erase(it);
      else ++it;
    }
  g_order = std::move(order);
  for (auto it = g_cameras.begin(); it != g_cameras.end();) {
    if (it->second.pass != g_pass) it = g_cameras.erase(it);
    else ++it;
  }
}

void settle_world_caches() {
  // The changed nodes first (0x004f7e50): each draw then starts with none
  // queued, so no draw brings a simulation change up to date in its place.
  update_changed();
  for (ListItem* item = list_head(kAllNodes); item; item = item->next) {
    Node* node = item->node;
    if (!node) continue;
    // The draw's clear of the changed mark (kChangedMark), once a step: on
    // every active node in the world tree, as the original's draw walked them.
    const uint32_t flags = node->flags();
    if ((flags & kChangedMark) && (flags & kActive) && (flags & kInWorldTree))
      node->set_flags(flags & ~kChangedMark);
    if (!is_live_object3d(node) || !(node->flags() & kInWorldTree)) continue;
    if (!(object_data(node)->get<uint32_t>(kFlagsOffset) & kWorldStale)) continue;
    // As class.cpp's world_matrix: the chain onto a matrix of its own, which
    // brings each stale cache on it up to date (0x004ed280).
    zmth::Mat34 scratch;
    zmth::push(&scratch);
    zmth::load_identity();
    node_to_world(node, 1);
    zmth::pop();
  }
}

void set_step_camera(StepCamera step_camera) { g_step_camera = step_camera; }

void set_camera_history_enabled(bool enabled) {
#ifdef MW3_PACKAGE_BUILD
  (void)enabled;
  const bool effective_enabled = false;
#else
  const bool effective_enabled = enabled;
#endif
  if (effective_enabled != g_camera_history_enabled)
    fixture_motion_source_reset();
  g_camera_history_enabled = effective_enabled;
}

bool camera_history_enabled() { return g_camera_history_enabled; }

std::uint64_t camera_history_epoch(const Node* node) {
  const auto found = g_cameras.find(node);
  return found == g_cameras.end() ? 0 : found->second.history_epoch;
}

void prepare_cameras() {
  Node* const steps_place = step_camera();
  std::vector<Node*> cameras;
  // Where the step camera goes among the others: where the last draw drew it,
  // else just after the first (the player view's, which the draw draws just
  // before its zoom pass).
  size_t steps_place_at = 1;
  if (g_drawn_cameras.empty()) {
    // Before the mission's first draw (a frame of two steps at below 30 fps
    // runs both before it), the cameras on the cameras' list a draw would draw.
    for (ListItem* item = list_head(kCameras); item; item = item->next)
      if (item->node != steps_place && is_live_camera(item->node) && camera_would_draw(item->node))
        cameras.push_back(item->node);
  } else {
    // Still a camera of the engine's: a set kept across the pause menu
    // (clear(true)) could name one the menu's own pools have since dropped.
    for (Node* camera : g_drawn_cameras) {
      if (camera == steps_place) steps_place_at = cameras.size();
      else if (on_camera_list(camera) && is_live_camera(camera)) cameras.push_back(camera);
    }
  }
  // The zoom window's camera by the step's own state, not by whether the last
  // draw drew it: a draw between two steps (30 fps and up) and none (below)
  // then give the steps the same cameras, the frame it opens or closes too.
  // It is placed in turn, after the cameras before it are prepared: it takes
  // the player camera's zone as that camera's preparing just left it. The
  // weapons' zone list is the last prepared camera's, as in the draw.
  // A step camera with no placer (#703) is never placed, so never prepared.
  const bool step_camera_usable = steps_place && g_step_camera.place && on_camera_list(steps_place) &&
                                  is_live_camera(steps_place);
  steps_place_at = std::min(steps_place_at, cameras.size());
  bool placed = false;
  for (size_t i = 0; i <= cameras.size(); ++i) {
    if (i == steps_place_at && step_camera_usable && g_step_camera.place()) {
      placed = true;
      camera_prepare(steps_place);
    }
    if (i < cameras.size()) camera_prepare(cameras[i]);
  }
  const bool just_opened = placed && g_step_camera_placed_last != steps_place;
  if (just_opened) {
    auto found = g_cameras.find(steps_place);
    if (found != g_cameras.end()) {
      found->second.has_previous = false;  // this step's `record` takes both ends
      // Several simulation steps may close and reopen zoom without a draw.
      if (g_camera_history_enabled)
        found->second.history_epoch = next_camera_history_epoch();
    }
  }
  g_step_camera_placed_last = placed ? steps_place : nullptr;
}

void apply(float alpha) {
  set_drawing_between_steps(true);
  g_before_draw.clear();
  g_cameras_before.clear();
  g_followers.clear();
  rendered_cameras().clear();
  std::memcpy(g_zones_before, zmod::zones().list, sizeof g_zones_before);
  // Walked from list 6, never from the records: only a node on the list is
  // known to be live, so a record is only ever read through a live node.
  g_marked.clear();
  for (ListItem* item = list_head(kAllNodes); item; item = item->next) {
    Node* node = item->node;
    if (!node) continue;
    if (node->flags() & kChangedMark) g_marked.push_back(node);
    if (is_live_camera(node)) {
      keep_camera(node);
      continue;
    }
    if (!is_live_object3d(node)) continue;
    const Transforms now = read_transforms(node);
    load_ahead_with_record(g_before_draw.size());
    Record* known = find_record(node, g_before_draw.size());
    BeforeDraw& b = g_before_draw.emplace_back();
    b.node = node;
    b.data_flags = object_data(node)->get<uint32_t>(kFlagsOffset);
    std::memcpy(b.local, now.local, kMatrixBytes);
    std::memcpy(b.world, now.world, kMatrixBytes);
    if (!known) continue;
    Record& r = *known;
    if (!r.has_previous) continue;
    // Moved since its last record, outside a step (a placement between frames,
    // a tool): the records are out of date, so it is drawn as it is and its
    // records start again at the next step.
    if (!same_matrix(now.local, r.current.local)) {
      r.has_previous = false;
      continue;
    }
    const bool local_moved = !same_matrix(r.previous.local, r.current.local);
    const bool world_moved = r.previous.world_valid && r.current.world_valid &&
                             !same_matrix(r.previous.world, r.current.world);
    if (!local_moved && !world_moved) continue;
    const bool jumped = distance(r.previous.local, r.current.local) > kSnapDistance ||
                        (world_moved && distance(r.previous.world, r.current.world) > kSnapDistance);
    if (jumped) continue;
    Object3d* data = object_data(node);
    if (local_moved) blend_matrix(r.previous.local, r.current.local, alpha, data->floats(kLocalOffset));
    if (world_moved && now.world_valid) blend_matrix(r.previous.world, r.current.world, alpha, data->floats(kWorldOffset));
    std::memcpy(b.applied_local, data->floats(kLocalOffset), kMatrixBytes);
    b.blended = true;
    r.blended = true;
    mark_sphere_stale(node);
  }
  // Blending a parented camera marks its children. Take every node's snapshot
  // first, so neither their marks nor their cache flags include apply's changes.
  for (CameraBefore& c : g_cameras_before) {
    apply_camera(c.node, alpha);
    c.posed = read_camera(c.node, &c.left);
  }
}

void restore() {
  for (std::size_t i = 0; i < g_before_draw.size(); ++i) {
    // g_before_draw has one entry for each of g_order's, while the list has not changed.
    if (i + kNodesAhead < g_order.size()) load_node_early(g_order[i + kNodesAhead]);
    const BeforeDraw& b = g_before_draw[i];
    Node* node = b.node;
    if (!is_live_object3d(node)) continue;
    if (b.blended) {
      auto found = g_records.find(node);
      if (found != g_records.end()) found->second.blended = false;
      mark_sphere_stale(node);  // the draw's sphere is the blended place's
    }
    Object3d* data = object_data(node);
    const uint32_t flags = data->get<uint32_t>(kFlagsOffset);
    // What apply left in the local transform: its blend, or the node as found.
    const float* left = b.blended ? b.applied_local : b.local;
    // Something during the draw moved the node itself (a camera, a placed
    // mech): its new transform stands. Some movers write the local floats
    // without marking the cache, so the cache is marked stale and rebuilt.
    // (Not a node following a camera, the horizon: that the draw moves to the
    // drawn camera, and each step's camera_prepare to the exact one.)
    const bool moved = !same_matrix(data->floats(kLocalOffset), left);
    if (moved && std::find(g_followers.begin(), g_followers.end(), node) == g_followers.end()) {
      data->put<uint32_t>(kFlagsOffset, flags | kWorldStale);
      continue;
    }
    // As the draw found it, the cache's content and its stale flag both: the
    // game reads a cache's matrix stale or not (a vehicle's turret turn), so a
    // stale one the draw rebuilt from the blended chain must not stay either.
    std::memcpy(data->floats(kLocalOffset), b.local, kMatrixBytes);
    std::memcpy(data->floats(kWorldOffset), b.world, kMatrixBytes);
    // The whole word: a node update in the draw also builds the local matrix
    // from the angles and clears its flag (1), which this local's content undoes.
    data->put<uint32_t>(kFlagsOffset, b.data_flags);
  }
  g_before_draw.clear();
  // Undo marks added by apply or a trailing cockpit horizon_follow as well as
  // marks cleared by the renderers. A leaked mark with a restored clean cache
  // makes the next move skip that child in node_mark_unk25.
  for (ListItem* item = list_head(kAllNodes); item; item = item->next)
    if (Node* node = item->node) node->set_flags(node->flags() & ~kChangedMark);
  for (Node* node : g_marked) node->set_flags(node->flags() | kChangedMark);
  g_marked.clear();
  restore_cameras();
  g_followers.clear();
  set_drawing_between_steps(false);
}

namespace {
// hold's copies of a camera's place and angles, written back by held.
std::unordered_map<const Node*, CameraPose> g_held_cameras;
}  // namespace

float* hold(Node* node) {
  if (!node) return nullptr;
  if (is_live_object3d(node)) {
    for (const BeforeDraw& b : g_before_draw)
      if (b.node == node) return object_data(node)->floats(kLocalOffset);
    return nullptr;  // not kept by apply, so restore could not put it back
  }
  if (!is_live_camera(node)) return nullptr;
  for (const CameraBefore& c : g_cameras_before) {
    if (c.node != node || !c.posed) continue;
    CameraPose& pose = g_held_cameras[node];
    if (!read_camera(node, &pose)) return nullptr;
    return pose.position;  // position then angles, six floats in a row
  }
  return nullptr;
}

void held(Node* node) {
  if (!node) return;
  if (is_live_object3d(node)) {
    for (BeforeDraw& b : g_before_draw) {
      if (b.node != node) continue;
      // What apply left is now the held turn, so restore sees no move by the
      // draw and puts the step's transform, cache and flags back.
      Object3d* data = object_data(node);
      std::memcpy(b.applied_local, data->floats(kLocalOffset), kMatrixBytes);
      b.blended = true;
      data->put<uint32_t>(kFlagsOffset, data->get<uint32_t>(kFlagsOffset) | kWorldStale);
      mark_sphere_stale(node);
      node_mark_unk25(node);  // its subtree's world matrices made again from it (restore puts the marks back)
    }
    return;
  }
  auto found = g_held_cameras.find(node);
  if (found == g_held_cameras.end() || !is_live_camera(node)) return;
  set_camera(node, found->second);  // through its setters, as apply_camera sets a blend
  for (CameraBefore& c : g_cameras_before)
    if (c.node == node) c.posed = read_camera(node, &c.left);  // so restore puts the step's pose back
  g_held_cameras.erase(found);
}

void forget(const Node* node) {
  if (g_step_camera_placed_last == node) g_step_camera_placed_last = nullptr;  // its slot may be reused
  g_records.erase(node);
  g_order.clear();
  g_cameras.erase(node);
  g_blended_cameras.erase(std::remove(g_blended_cameras.begin(), g_blended_cameras.end(), node), g_blended_cameras.end());
  g_cameras_before.erase(std::remove_if(g_cameras_before.begin(), g_cameras_before.end(),
                                        [node](const CameraBefore& c) { return c.node == node; }),
                         g_cameras_before.end());
  g_followers.erase(std::remove(g_followers.begin(), g_followers.end(), node), g_followers.end());
  std::vector<Node*>* const lists[] = {&rendered_cameras(), &g_drawn_cameras, &g_marked};
  for (std::vector<Node*>* nodes : lists)
    nodes->erase(std::remove(nodes->begin(), nodes->end(), node), nodes->end());
  g_before_draw.erase(std::remove_if(g_before_draw.begin(), g_before_draw.end(),
                                     [node](const BeforeDraw& b) { return b.node == node; }),
                      g_before_draw.end());
}

void clear(bool keep_drawn_cameras) {
  g_records.clear();
  g_order.clear();
  g_cameras.clear();
  g_blended_cameras.clear();
  g_cameras_before.clear();
  g_followers.clear();
  rendered_cameras().clear();
  if (!keep_drawn_cameras) g_drawn_cameras.clear();
  g_marked.clear();
  g_before_draw.clear();
  g_step_camera_placed_last = nullptr;
  // A draw that threw between apply and restore leaves no frame half drawn here.
  set_drawing_between_steps(false);
}

// Ours (#781): photo-mode drawing guard and strict state-restoring scope.
namespace {
int g_photo_drawing_depth = 0;

struct SavedRecordFlags {
    Record *record = nullptr;
    bool has_previous = false;
    bool blended = false;
};

struct SavedCameraRecordFlags {
    CameraRecord *record = nullptr;
    CameraPose applied{};
    bool has_previous = false;
    bool blended = false;
    std::uint64_t history_epoch{};
};

// The bytes of a node's class data that a draw can change, and how many there
// are. Empty for a class whose data the frozen draw leaves alone.
struct ClassData {
    uint8_t *bytes = nullptr;
    size_t size = 0;
};

ClassData class_data_of(Node *node) {
    if (!node->data)
        return {};
    switch (node->cls()) {
    case 1:
        return {static_cast<Camera *>(node->data)->raw, sizeof(Camera::raw)};
    case 2:
        // HUD subviews change fog values and pending fog bits. Preserve the
        // world data itself as well as the pushed renderer fog.
        return {static_cast<World *>(node->data)->raw, sizeof(World::raw)};
    case 5:
        return {static_cast<Object3d *>(node->data)->raw, sizeof(Object3d::raw)};
    case 8:
        return {static_cast<Animate *>(node->data)->raw, sizeof(Animate::raw)};
    case 9:
        return {static_cast<Light *>(node->data)->raw, sizeof(Light::raw)};
    default:
        return {};
    }
}

// One record per node, every frozen frame (10,800 nodes in c1m1), so it holds
// only what every node has. The class data differs in size by class (0x90 bytes
// for an object3d, 0x1e8 for a camera) and is kept end to end in
// SavedState::class_data: a record with room for every class was 1.7 KB, 18 MB
// to fill and copy back for each frame drawn.
struct SavedNodeState {
    Node *node = nullptr;
    uint64_t life = 0;
    uint8_t raw[sizeof(Node::raw)];
    int32_t data_class = 0;  // the class whose data was saved; 0 for none
    size_t data_offset = 0;  // where it starts in SavedState::class_data
    zmod::Model *model = nullptr;
    uint32_t model_flags = 0;
    float model_morph_factor = 0.0f;
};

// A camera's four node pointers (+0x00..+0x0c) live beside its raw bytes.
struct SavedCameraNodes {
    Node *camera_node = nullptr;
    uint64_t life = 0;
    Node *nodes[4] = {};
};

struct SavedModelLight {
    zmod::Light *light = nullptr;
    uint8_t raw[sizeof(zmod::Light::raw)] = {};
    uint16_t color = 0;
};

struct SavedCasterSlope {
    zmod::ShadowCaster *caster = nullptr;
    float slope_cam[3] = {};
};
} // namespace

struct PhotoDrawScope::SavedState {
    std::vector<BeforeDraw> before_draw;
    std::vector<CameraBefore> cameras_before;
    std::vector<Node *> blended_cameras;
    std::vector<Node *> followers;
    std::vector<Node *> drawn_cameras;
    std::vector<Node *> rendered_cameras_list;
    std::vector<Node *> marked;
    uint8_t zones_before[4] = {};
    std::vector<SavedRecordFlags> record_flags;
    std::vector<SavedCameraRecordFlags> camera_record_flags;
    std::vector<SavedNodeState> nodes;
    std::vector<uint8_t> class_data;
    std::vector<SavedCameraNodes> camera_nodes;
    std::vector<SavedModelLight> model_lights;
    UpdateHooks update_hooks;
    SegmentOptions segment_options;
    SceneWalk scene_walk;
    zmod::Zones zones;
    zmod::WalkState walk_state;
    zmod::ViewPolygon view_polygon;
    zmod::LightList light_list;
    zmod::Lighting lighting;
    zmod::DrawState draw_state;
    zmod::Fog fog;
    zrndr::DeviceFog device_fog;
    zrndr::FogColor fog_color;
    zrndr::FogColor light_color;
    zrndr::FogColor mix_color;
    zmod::ShadowCasters shadow_casters;
    std::vector<SavedCasterSlope> caster_slopes;
    zmth::MatrixStack matrix_stack;
    zmth::StackFaults stack_faults;
    zmth::View view;
    zmth::Projection projection;
};

bool photo_drawing() { return g_photo_drawing_depth > 0; }

PhotoDrawScope::PhotoDrawScope(float entry_alpha) : saved_(std::make_unique<SavedState>()) {
    SavedState &saved_state = *saved_;
    saved_state.before_draw = g_before_draw;
    saved_state.cameras_before = g_cameras_before;
    saved_state.blended_cameras = g_blended_cameras;
    saved_state.followers = g_followers;
    saved_state.drawn_cameras = g_drawn_cameras;
    saved_state.rendered_cameras_list = rendered_cameras();
    saved_state.marked = g_marked;
    std::memcpy(saved_state.zones_before, g_zones_before, sizeof saved_state.zones_before);

    // Record in-place flags so g_records never rehashes and g_order pointers stay valid.
    saved_state.record_flags.reserve(g_records.size());
    for (auto &[node_key, rec] : g_records) {
        (void)node_key;
        saved_state.record_flags.push_back({&rec, rec.has_previous, rec.blended});
    }
    saved_state.camera_record_flags.reserve(g_cameras.size());
    for (auto &[node_key, rec] : g_cameras) {
        (void)node_key;
        saved_state.camera_record_flags.push_back(
            {&rec, rec.applied, rec.has_previous, rec.blended, rec.history_epoch});
    }

    // Sized before filling: growing these a step at a time copied the records
    // several times over. Most nodes are object3ds, so that is the size guessed.
    size_t node_count = 0;
    for (ListItem *item = list_head(kAllNodes); item; item = item->next)
        if (item->node)
            ++node_count;
    saved_state.nodes.reserve(node_count);
    saved_state.class_data.reserve(node_count * sizeof(Object3d::raw));
    for (ListItem *item = list_head(kAllNodes); item; item = item->next) {
        Node *node = item->node;
        if (!node)
            continue;
        SavedNodeState &entry = saved_state.nodes.emplace_back();
        entry.node = node;
        entry.life = node->fixture_life;
        std::memcpy(entry.raw, node->raw, sizeof entry.raw);
        const ClassData class_data = class_data_of(node);
        if (class_data.size) {
            entry.data_class = node->cls();
            entry.data_offset = saved_state.class_data.size();
            saved_state.class_data.insert(saved_state.class_data.end(), class_data.bytes,
                                          class_data.bytes + class_data.size);
        }
        if (entry.data_class == 1) {
            SavedCameraNodes &saved_camera = saved_state.camera_nodes.emplace_back();
            saved_camera.camera_node = node;
            saved_camera.life = node->fixture_life;
            const auto *camera_data = static_cast<const Camera *>(node->data);
            for (int i = 0; i < 4; ++i)
                saved_camera.nodes[i] = camera_data->nodes[i];
        }
        if (node->model) {
            entry.model = node->model;
            std::memcpy(&entry.model_flags, node->model->header + 8, sizeof entry.model_flags);
            std::memcpy(&entry.model_morph_factor, node->model->header + 0x24,
                        sizeof entry.model_morph_factor);
            if (node->model->lights) {
                const uint32_t light_count = node->model->count(0x20);
                for (uint32_t i = 0; i < light_count; ++i) {
                    SavedModelLight &saved_light = saved_state.model_lights.emplace_back();
                    saved_light.light = &node->model->lights[i];
                    std::memcpy(saved_light.raw, saved_light.light->raw, sizeof saved_light.raw);
                    saved_light.color = saved_light.light->color;
                }
            }
        }
    }

    saved_state.update_hooks = update_hooks();
    saved_state.segment_options = segment_options();
    saved_state.scene_walk = scene_walk();
    saved_state.zones = zmod::zones();
    saved_state.walk_state = zmod::walk_state();
    saved_state.view_polygon = zmod::view_polygon();
    saved_state.light_list = zmod::light_list();
    saved_state.lighting = zmod::lighting();
    saved_state.draw_state = zmod::draw_state();
    saved_state.fog = zmod::fog();
    saved_state.device_fog = zrndr::device_fog();
    saved_state.fog_color = zrndr::fog_color();
    saved_state.light_color = zrndr::light_color();
    saved_state.mix_color = zrndr::mix_color();
    saved_state.shadow_casters = zmod::shadow_casters();
    for (zmod::ShadowCaster *caster = zmod::caster_list(); caster; caster = caster->next) {
        SavedCasterSlope &slope = saved_state.caster_slopes.emplace_back();
        slope.caster = caster;
        std::memcpy(slope.slope_cam, caster->slope_cam, sizeof slope.slope_cam);
    }
    saved_state.matrix_stack = zmth::matrix_stack();
    saved_state.stack_faults = zmth::stack_faults();
    saved_state.view = zmth::view();
    saved_state.projection = zmth::projection();

    ++g_photo_drawing_depth;
    // Ours (#781): ground/flare queries and node-to-world can settle list 7.
    // A frozen draw must leave those pending updates for the next live step.
    update_hooks().update_node = nullptr;
    update_hooks().frame_update = nullptr;
    update_hooks().pending = nullptr;
    try {
        apply(entry_alpha);
    } catch (...) {
        restore_state();
        throw;
    }
}

PhotoDrawScope::~PhotoDrawScope() { restore_state(); }

void PhotoDrawScope::restore_state() noexcept {
    if (!saved_)
        return;
    SavedState &saved_state = *saved_;

    for (const SavedNodeState &entry : saved_state.nodes) {
        Node *node = entry.node;
        // Ours (#781): native node_alloc preserves the pool link, without setting
        // kNodeLive. The registered lifetime identifies the same borrowed node.
        if (!node || node->fixture_life != entry.life)
            continue;
        std::memcpy(node->raw, entry.raw, sizeof entry.raw);
        // Only into data of the class it was read from, and of that size.
        const ClassData class_data = class_data_of(node);
        if (entry.data_class != 0 && node->cls() == entry.data_class && class_data.size) {
            std::memcpy(class_data.bytes, saved_state.class_data.data() + entry.data_offset,
                        class_data.size);
        }
        if (entry.model) {
            std::memcpy(entry.model->header + 8, &entry.model_flags, sizeof entry.model_flags);
            std::memcpy(entry.model->header + 0x24, &entry.model_morph_factor,
                        sizeof entry.model_morph_factor);
        }
    }

    for (const SavedCameraNodes &saved_camera : saved_state.camera_nodes) {
        Node *node = saved_camera.camera_node;
        if (node->fixture_life != saved_camera.life || node->cls() != 1 || !node->data)
            continue;
        auto *camera_data = static_cast<Camera *>(node->data);
        for (int i = 0; i < 4; ++i)
            camera_data->nodes[i] = saved_camera.nodes[i];
    }

    // Restore model lights in reverse so shared models keep the first-captured state.
    for (auto it = saved_state.model_lights.rbegin(); it != saved_state.model_lights.rend(); ++it) {
        if (!it->light)
            continue;
        std::memcpy(it->light->raw, it->raw, sizeof it->raw);
        it->light->color = it->color;
    }

    for (const SavedCasterSlope &slope : saved_state.caster_slopes) {
        if (slope.caster)
            std::memcpy(slope.caster->slope_cam, slope.slope_cam, sizeof slope.slope_cam);
    }

    update_hooks() = saved_state.update_hooks;
    segment_options() = saved_state.segment_options;
    scene_walk() = saved_state.scene_walk;
    zmod::zones() = saved_state.zones;
    zmod::walk_state() = saved_state.walk_state;
    zmod::view_polygon() = saved_state.view_polygon;
    zmod::light_list() = saved_state.light_list;
    zmod::lighting() = saved_state.lighting;
    zmod::draw_state() = saved_state.draw_state;
    zmod::fog() = saved_state.fog;
    zmod::fog_set_on(saved_state.fog.on);
    zrndr::device_fog() = saved_state.device_fog;
    zrndr::fog_color() = saved_state.fog_color;
    zrndr::light_color() = saved_state.light_color;
    zrndr::mix_color() = saved_state.mix_color;
    zmod::shadow_casters() = saved_state.shadow_casters;
    zmth::matrix_stack() = saved_state.matrix_stack;
    zmth::stack_faults() = saved_state.stack_faults;
    zmth::view() = saved_state.view;
    zmth::projection() = saved_state.projection;

    for (const SavedRecordFlags &rec : saved_state.record_flags) {
        rec.record->has_previous = rec.has_previous;
        rec.record->blended = rec.blended;
    }
    for (const SavedCameraRecordFlags &rec : saved_state.camera_record_flags) {
        rec.record->applied = rec.applied;
        rec.record->has_previous = rec.has_previous;
        rec.record->blended = rec.blended;
        rec.record->history_epoch = rec.history_epoch;
    }
    // Swap vectors in noexcept restore so no allocation can occur during unwind.
    g_before_draw.swap(saved_state.before_draw);
    g_cameras_before.swap(saved_state.cameras_before);
    g_blended_cameras.swap(saved_state.blended_cameras);
    g_followers.swap(saved_state.followers);
    g_drawn_cameras.swap(saved_state.drawn_cameras);
    rendered_cameras().swap(saved_state.rendered_cameras_list);
    g_marked.swap(saved_state.marked);
    std::memcpy(g_zones_before, saved_state.zones_before, sizeof g_zones_before);

    if (g_photo_drawing_depth > 0)
        --g_photo_drawing_depth;
    if (g_photo_drawing_depth == 0)
        set_drawing_between_steps(false);
    saved_.reset();
}

}  // namespace zcls::interp
