#pragma once
#include <vector>

#include "platform/render3d.h"

namespace zcls { struct Node; }
namespace zeff { struct AnimDef; }
namespace zmod { struct Puffer; }

// Ours (#895): the Core Critical missile exhaust's game side. It reads the
// rockets in flight (zWeapon's active lists) and never writes game state;
// the renderer draws the flames and lights (docs/weapon-effects.md).
namespace mech3 {

// Ours (#948): non-owning render-producer view of a replay rocket round owned
// by Replay3dView. While a replay source pointer is set on the producer thread
// (even when empty), collect_missile_exhausts and classify_puffer read only it
// and never fall back to zWeapon's live pool.
struct ReplayRocket {
  uint64_t shot_id = 0;
  zcls::Node* node = nullptr;
  const zeff::AnimDef* flyout_anim = nullptr;
  const zeff::AnimDef* attached_anim = nullptr;
  const zeff::AnimDef* model_anim = nullptr;
};

void set_replay_rockets(const std::vector<ReplayRocket>* rockets);
void clear_replay_rockets(const std::vector<ReplayRocket>& owner);

// The BALLISTICS keys of the rocket weapons: LRM5..20, SRM2..6, the Streak
// SRMs, NARC, the TAG airstrike's missiles and the scripted background LRMs.
bool is_rocket_key(const char* key);

// Every rocket body flying now, one record per body mesh under each flying
// shot's node (a multi-rocket model gives several). Call it while the world
// is drawn: only then are the nodes' matrices the frame's interpolated pose
// (docs/fixed-step.md); elsewhere they are the last simulation step's.
void collect_missile_exhausts(std::vector<platform::MissileExhaust>& out);

// PuffHooks::classify: kPuffTagMissileTrail for a puffer that belongs to a
// flying rocket's animations (its FLYOUT ANIMATION, ANIMATION_ATTACHED or
// model animation: the LRMs' trailpuffer2 is miss_lo.flt's, the model
// animation), else kPuffTagNone. Always none unless the renderer wants the
// missile exhaust.
uint8_t classify_puffer(const zmod::Puffer* puffer);

// The camera a flame is drawn through: puff_draw's view matrix with the
// projection folded in (x * fx_near, y * fy_near, z * inv_near), the screen
// centre, and the near plane in that space (near_z * inv_near).
struct FlameView {
  float m[12] = {};
  float cx = 0, cy = 0;
  float fx_near = 0, fy_near = 0;
  float near_plane = 1;
  // The factor folded into depth (inv_near), so a caller can get back true
  // view-space distances: x / fx_near, y / fy_near, z / z_scale (#939).
  float z_scale = 1;
  float inv_near = 1;  // the folding of z (ours, #997: world rain's depth offsets)
};

// One flame polygon as screen vertices for a triangle fan: a quad cut by the
// near plane has 3 to 5 corners. The renderer draws the flame from the UVs:
// v runs 0 at the nozzle to 1 at the tail; u 0..1 across a ribbon, and
// kFlameGlowU..kFlameGlowU + 1 across the round nozzle glow.
constexpr float kFlameGlowU = 2.0f;
struct FlameFan {
  platform::TLVertex v[5] = {};
  int count = 0;
};

// The camera being drawn through now, as puff_draw sets it up. Valid only
// inside the world render (the puffer step).
FlameView current_flame_view();

// A point in FlameView space with its UVs, and a quad of them cut at the near
// plane and projected to screen vertices (white, no fog). False when nothing
// is in front. Shared with the modern blast (blast.cpp, #939).
struct ViewVertex {
  float p[3];  // in FlameView space
  float u, v;
};
ViewVertex to_view(const FlameView& view, const float world[3], float u, float v);
bool clip_and_project(const ViewVertex (&quad)[4], const FlameView& view, FlameFan& out);

// A body's flame: two crossed ribbons along its axis and a glow facing the
// camera at the nozzle, each cut at the near plane; none behind the camera.
// `time` (seconds) drives a slight flicker that differs per body.
std::vector<FlameFan> flame_fans(const platform::MissileExhaust& body, const FlameView& view, float time);

// The world render's puffer step, after zmod::puff_draw: when the renderer
// wants the missile exhaust, queue every flying body's flame as transparent
// polygons labelled EffectSpriteKind::MissileExhaust, then hand the bodies to
// the renderer for its lights.
void draw_missile_exhausts();

}  // namespace mech3
