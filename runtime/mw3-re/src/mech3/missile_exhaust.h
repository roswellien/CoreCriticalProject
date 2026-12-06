#pragma once
#include <vector>

#include "platform/render3d.h"

namespace zmod { struct Puffer; }

// Ours (#895): the Core Critical missile exhaust's game side. It reads the
// rockets in flight (zWeapon's active lists) and never writes game state;
// the renderer draws the flames and lights (docs/weapon-effects.md).
namespace mech3 {

// The BALLISTICS keys of the rocket weapons: LRM5..20, SRM2..6, the Streak
// SRMs, NARC, the TAG airstrike's missiles and the scripted background LRMs.
bool is_rocket_key(const char* key);

// Every rocket body flying now, one record per body mesh under each flying
// shot's node (a multi-rocket model gives several). Called while the world
// is drawn, so the node matrices are the drawn ones.
void collect_missile_exhausts(std::vector<platform::MissileExhaust>& out);

// PuffHooks::classify: kPuffTagMissileTrail for a puffer that belongs to a
// flying rocket's animations (its FLYOUT ANIMATION, ANIMATION_ATTACHED or
// model animation: the LRMs' trailpuffer2 is miss_lo.flt's, the model
// animation), else kPuffTagNone. Always none unless the renderer wants the
// missile exhaust.
uint8_t classify_puffer(const zmod::Puffer* puffer);

}  // namespace mech3
