#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "gamez/znetwork/dedicated_loadout.h"
#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/dedicated_mech_choice.h"

namespace mech3 {
struct Config;
struct Mech;
struct MechControls;
}  // namespace mech3

// The half of RoundWorld that needs the mech's own headers, which cannot be included
// together with the app's (their Handles differ).
namespace mw3server::detail {

// A mech that the game can build. Must outlive the mech that is made of it.
struct PreparedMech {
  znet::DedicatedLoadout loadout;
  bool is_own_choice = false;
  mech3::Config* config = nullptr;
  std::shared_ptr<mech3::Config> owned_config;  // empty for the game's own ones
};

// False if the game has no such mech.
bool prepare_stock_mech(const mech3::DedicatedMechChoice& choice, PreparedMech* out);
// The pilot's choice, or the replacement if there is none or it is not allowed. False if
// the rules allow no mech at all.
bool prepare_chosen_mech(const std::optional<znet::DedicatedLoadout>& choice,
                         const znet::DedicatedMechRules& rules, PreparedMech* out);

struct SpawnOutcome {
  mech3::Mech* mech = nullptr;
  mech3::MechControls* controls = nullptr;
  bool ok = false;
};

bool read_stock_spawn_point(const char* name, float pos[3], float* yaw);
SpawnOutcome spawn_local_mech(const PreparedMech& prepared, const char* name,
                              const float spawn_pos[3], float spawn_yaw);
// Where the original lets a destroyed player start again.
bool find_respawn_place(const std::vector<mech3::Mech*>& opponents, int32_t slot,
                        float position[3], float* yaw);
bool remake_local_mech(mech3::Mech* mech, const PreparedMech& prepared, const char* name,
                       const float position[3], float yaw);
bool is_wreck_at_rest(const mech3::Mech& mech);
// Harmless for one that is destroyed already.
void destroy_mech(mech3::Mech* mech);
void apply_controls(mech3::Mech* mech, const znet::DedicatedControls& wanted);
znet::DedicatedMechState read_mech_state(const mech3::Mech& mech);
bool verify_no_local_player_mech();
void reset_mech_globals_and_hooks();

}  // namespace mw3server::detail
