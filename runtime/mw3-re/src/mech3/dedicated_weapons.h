#pragma once
#include <array>

#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/mech.h"

// The weapons' and switches' part of a pilot's controls. The server and the pilot's
// own game hand them to the mech in the same way, so that both fire the same shots.
namespace mech3 {

// The game's own number for this key (Mech::command).
int32_t command_number(znet::PilotCommand command);

// What the pilot's cockpit has selected, aimed at and locked onto. The presses
// are not in it. `opponents` are the mechs by their places, null where there is none.
using DedicatedOpponentMechs = std::array<const Mech*, znet::kDedicatedPlaces>;
void read_dedicated_weapon_controls(const Mech& mech, const DedicatedOpponentMechs& opponents,
                                    znet::DedicatedControls* controls);

// The mech's own contact for `opponent`, null when its sensors do not see it.
ai::Contact* contact_of(const Mech& mech, const Mech* opponent);

// Every mech is every other one's enemy in a free-for-all, so an anti-missile system may
// shoot down all missiles but its own mech's. For World::is_enemy_shot.
bool is_shot_of_another(const Mech& ams_mech, const zwep::Projectile& shot);

// Aim, arms and trigger, before the mech's step.
void apply_dedicated_weapon_controls(Mech& mech, const znet::DedicatedControls& wanted);

}  // namespace mech3
