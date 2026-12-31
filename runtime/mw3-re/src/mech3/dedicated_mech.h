#pragma once
#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/dedicated_mech_choice.h"
#include "mech3/mech.h"

// A dedicated round's mech, the same on the server and on the pilot's own
// client: both hand the same controls to the same game code. Whatever one side
// did differently would make the two mechs drift apart.
namespace mech3 {

struct Config;
struct MechData;

// The loadout of a stock variant. Null if the game has none with this number: a
// player's own and the training's come after them in the same list.
Config* stock_variant(MechData& data, int32_t variant);

// Puts a new mech into the world at exactly this place, safe from damage.
void place_dedicated_mech(Mech& mech, const float position[3], float yaw);

// Before a mech is made again in its own memory. The server gives a wreck's effects the
// time to end, but a client that was away can hear of a death only just before the new mech.
void end_effects_of_old_mech(Mech& mech);

// Hands one step's controls to the mech, before its controls' own update.
void apply_dedicated_controls(Mech& mech, const znet::DedicatedControls& wanted);

// All but the position, which only the app's side can read, and the pilot's
// numbers.
znet::DedicatedMechState read_dedicated_state(const Mech& mech);

// How far the mech is through its two steps, 0 to 1 (DedicatedMechState::stride),
// and moving it on from there, or back, by such a part.
float dedicated_stride_of(const Mech& mech);
void move_dedicated_stride(Mech& mech, float part);

}  // namespace mech3
