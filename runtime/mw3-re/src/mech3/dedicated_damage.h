#pragma once
#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/mech.h"

// What is left of a dedicated round's mech: read on the server, and taken over by
// the pilots' own games, where hits are only shown (Mech::is_hurt_by_server_only).
namespace mech3 {

// Fills in the damage, the limp, the lost weapons and what is switched on. Not
// who destroyed the mech.
void read_dedicated_damage(const Mech& mech, znet::DedicatedMechState* state);
// The numbers in the pilot's cockpit.
znet::DedicatedCockpitState read_dedicated_cockpit(const Mech& mech);

// Makes the mech look and work like the server's: parts are lost, it limps, and
// it is destroyed. `destroyer` is the mech that gets the kill, itself for its own
// heat; used only in the call that destroys the mech, which returns true.
bool take_dedicated_damage(Mech& mech, const znet::DedicatedMechState& state, Mech* destroyer);

// The falls, as Mech::knocked_down() numbers them.
enum class DedicatedFall { kNone = 0, kForward = 3, kBackward = 4 };
// The fall that the server's mech is in or lies after. None while it gets up.
DedicatedFall dedicated_fall_of(const znet::DedicatedMechState& state);
bool is_on_the_ground(const Mech& mech);
// Makes this mech fall, although only the server decides that. False if it cannot.
bool make_dedicated_fall(Mech& mech, DedicatedFall fall);

}  // namespace mech3
