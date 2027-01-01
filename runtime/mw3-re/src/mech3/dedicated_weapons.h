#pragma once
#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/mech.h"

// The weapons' and switches' part of a pilot's controls. The server and the pilot's
// own game hand them to the mech in the same way, so that both fire the same shots.
namespace mech3 {

// The game's own number for this key (Mech::command).
int32_t command_number(znet::PilotCommand command);

// What the pilot's cockpit has selected, aimed at and locked onto. The presses
// are not in it. `opponent` is the mech of that place. It can be null.
void read_dedicated_weapon_controls(const Mech& mech, const Mech* opponent,
                                    uint8_t opponent_place, znet::DedicatedControls* controls);

// The mech's own contact for `opponent`, null when its sensors do not see it.
ai::Contact* contact_of(const Mech& mech, const Mech* opponent);

// Aim, arms and trigger, before the mech's step.
void apply_dedicated_weapon_controls(Mech& mech, const znet::DedicatedControls& wanted);

}  // namespace mech3
