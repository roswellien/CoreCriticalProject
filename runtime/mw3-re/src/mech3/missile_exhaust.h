#pragma once
#include <vector>

#include "platform/render3d.h"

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

}  // namespace mech3
