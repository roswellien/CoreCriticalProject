#pragma once

#include <array>
#include <cstddef>
#include <vector>

#include "gamez/znetwork/dedicated_motion.h"

namespace mech3 {
struct Mech;
}  // namespace mech3

// The fighting half of RoundWorld: what the pilots' controls do to the mechs'
// weapons, and what the weapons do to the mechs and the ground. Like the game's
// own state, there is only one of it in a process.
namespace mw3server::detail {

// The mechs of a world that has just loaded can fire and be hurt from now on, by
// the rules of a multiplayer game. Null for a place without a mech.
void begin_weapons(const std::array<mech3::Mech*, znet::kDedicatedPlaces>& mechs);
// A place that had no mech has this one now.
void add_mech(size_t place, mech3::Mech* mech);
// Before the mechs are deleted. Harmless if there was no begin.
void end_weapons();

// Hands one step's controls to the weapons, before the world makes the step.
// Nothing in the controls is trusted: they can only ask for what the game would
// let a player at this mech do.
void apply_weapon_controls(size_t place, const znet::DedicatedControls& wanted);
void finish_weapon_step();

// The place has another pilot, or the same one on a new connection. The mech
// stays as it is, but does nothing more on its own.
void forget_pilot_presses(size_t place);

// Those of all other places that still stand.
std::vector<mech3::Mech*> standing_opponents_of(size_t place);

// The place's mech leaves the round, and nobody gets a kill for it.
void take_out(size_t place);

// The place's mech was made anew. What its pilot pressed before that is over.
void begin_new_life(size_t place);

void read_weapons_and_damage(size_t place, znet::DedicatedMechState* mech,
                             znet::DedicatedCockpitState* cockpit);
// All since begin_weapons().
const std::vector<znet::DedicatedCrater>& craters_made();

}  // namespace mw3server::detail
