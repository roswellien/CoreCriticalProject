#pragma once
#include "gamez/znetwork/dedicated_motion.h"

// What can happen to a mech in a fight, done to the server's mech without a second
// pilot who would have to aim. In a file of its own because the mech's headers and
// the app's cannot be included together (their Handles differ).
namespace mech3 {
struct Mech;
}

enum class Misfortune {
  kLegHit,        // half of the left leg's structure is gone
  kLimp,          // on the left leg
  kFallForward,
  kFallBackward,
  kEngineHit,     // as a critical hit: 15 % less speed for good
  kOverheat,      // far enough for the mech to shut itself down
  kLoseLeftArm,
  kLoseLeftLeg,      // which destroys the mech
  kTorsoNearlyGone,  // the next hit there destroys the mech
  kDestroyed,     // by its own heat, as far as the server can tell
};

void strike(mech3::Mech& mech, Misfortune misfortune);

// A state in which nothing is damaged, for tests that make up the server's states.
void make_whole(znet::DedicatedMechState* state);
