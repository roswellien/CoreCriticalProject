// Mech/net-side helpers for RoundWorld. Kept in a separate translation unit
// from round_world.cpp because mw3core's mech headers define mech3::Handle as
// void*, while the app/mission headers define mech3::Handle as uint32_t.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_config.h"
#include "mech3/mech_control.h"
#include "mech3/mech_data.h"
#include "mech3/mech_dead.h"
#include "mech3/mech_lib.h"
#include "mech3/mech_net.h"
#include "mech3/mech_place.h"
#include "mech3/mech_reader.h"
#include "mech3/mission_launch.h"
#include "server/round_world_mech.h"

namespace mw3server::detail {

// The torso follows a pilot's controls. Without this it is an AI's, which aims.
constexpr int32_t kPilotedTorso = 1;

bool read_stock_spawn_point(const char* name, float pos[3], float* yaw) {
  if (!name || !pos || !yaw) return false;
  if (!mech3::net_calls().spawn_point) return false;
  if (!mech3::net_calls().spawn_point(name, pos, yaw)) return false;
  return std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]) &&
         std::isfinite(*yaw);
}

// Whether the game has the chassis' model and animations.
bool has_mech_data(int32_t roster) {
  mech3::MechData* data = mech3::mech_data(roster, 1);
  const bool is_complete = data != nullptr && data->x20 != 0;
  // This lookup counts as a use. Each mech has a use of its own.
  if (data != nullptr && data->refs > 0) --data->refs;
  return is_complete;
}

bool prepare_mech(const znet::DedicatedLoadout& loadout, bool is_own_choice, PreparedMech* out) {
  std::unique_ptr<mech3::Config> made;
  mech3::Config* config = mech3::config_for(loadout, &made);
  if (config == nullptr || !has_mech_data(loadout.roster)) return false;
  out->loadout = loadout;
  out->is_own_choice = is_own_choice;
  out->config = config;
  out->owned_config = std::move(made);
  return true;
}

bool prepare_stock_mech(const mech3::DedicatedMechChoice& choice, PreparedMech* out) {
  const auto loadout = mech3::stock_loadout(choice.roster, choice.variant);
  return loadout.has_value() && prepare_mech(*loadout, true, out);
}

bool prepare_chosen_mech(const std::optional<znet::DedicatedLoadout>& choice,
                         const znet::DedicatedMechRules& rules, PreparedMech* out) {
  if (choice.has_value()) {
    std::string fault = mech3::find_loadout_fault(*choice);
    if (fault.empty()) fault = mech3::find_rule_fault(*choice, rules);
    if (fault.empty() && prepare_mech(*choice, true, out)) return true;
    if (fault.empty()) fault = "it could not be built";
    std::fprintf(stderr, "mw3world: a pilot's mech was replaced: %s\n", fault.c_str());
  }
  const std::optional<znet::DedicatedLoadout> replacement = mech3::replacement_loadout(rules);
  return replacement.has_value() && prepare_mech(*replacement, false, out);
}

SpawnOutcome spawn_local_mech(const PreparedMech& prepared, const char* name,
                              const float spawn_pos[3], float spawn_yaw) {
  auto* controls = new mech3::MechControls();
  controls->init();
  mech3::MechData* data = mech3::mech_data(prepared.loadout.roster, 1);
  mech3::Mech* mech = mech3::mech_new(data, controls, prepared.config, name);
  if (!mech) {
    delete controls;
    return {};
  }
  mech3::place_dedicated_mech(*mech, spawn_pos, spawn_yaw);
  mech->torso->set_mode(kPilotedTorso);
  const bool valid_local_mech =
      mech->active && mech->collides && !mech->remote && mech->controls == controls;
  return {mech, controls, valid_local_mech};
}

// The original switches a dead mech off when its fall is over (Mech::update).
bool is_wreck_at_rest(const mech3::Mech& mech) { return !mech.active; }

// As the original does it (Missions::lose): the centre torso has nothing left inside.
void destroy_mech(mech3::Mech* mech) {
  constexpr int32_t kDestroyed = 10;  // Mech::anim_state
  if (mech->anim_state == kDestroyed) return;
  mech->torso->set_internal(0, 0);
  // That does nothing for a mech that was destroyed before and has landed on its feet
  // (RoundRules::kMostStepsUntilRespawn). This makes it a wreck again, and Mech::update()
  // switches it off.
  mech->anim_state = kDestroyed;
}

bool find_respawn_place(const std::vector<mech3::Mech*>& opponents, int32_t slot,
                        float position[3], float* yaw) {
  // From the original's lobby, which has eight places.
  constexpr int32_t kOffsets = 8;
  if (!mech3::net_farthest_start(opponents, position, yaw)) return false;
  mech3::net_spawn_offset(position, slot % kOffsets);
  return true;
}

// As the original does it for a destroyed player (net_pilot_respawn): made again in
// its own memory, so that every pointer to the mech stays valid.
bool remake_local_mech(mech3::Mech* mech, const PreparedMech& prepared, const char* name,
                       const float position[3], float yaw) {
  mech3::MechControls* const controls = mech->controls;
  mech3::dead_mechs().remove(mech);
  mech3::end_effects_of_old_mech(*mech);
  mech3::mech_rebuild(*mech, prepared.loadout.roster, name, prepared.config);
  mech->place(position, yaw);
  mech->in_dedicated_round = true;
  mech->torso->set_mode(kPilotedTorso);
  return mech->active && mech->collides && mech->controls == controls;
}

void apply_controls(mech3::Mech* mech, const znet::DedicatedControls& wanted) {
  if (!mech->is_powered_down()) {
    mech3::apply_dedicated_controls(*mech, wanted);
    return;
  }
  // The game ignores a player's controls while the mech is shut down. A changed
  // client could still send them.
  znet::DedicatedControls at_rest;
  at_rest.is_crouched = mech->crouched;
  mech3::apply_dedicated_controls(*mech, at_rest);
}

znet::DedicatedMechState read_mech_state(const mech3::Mech& mech) {
  return mech3::read_dedicated_state(mech);
}

bool verify_no_local_player_mech() {
  const mech3::World& w = mech3::world();
  return w.mission_player == nullptr && w.player == nullptr && mech3::launched_mech() == nullptr;
}

void reset_mech_globals_and_hooks() {
  mech3::set_launch_hooks(nullptr);
  mech3::set_mech_data_hooks(nullptr);
  mech3::set_mechlib_hooks(nullptr);
  mech3::net_calls() = mech3::NetCalls{};
  mech3::place_calls() = mech3::PlaceCalls{};
  mech3::world() = mech3::World{};
}

}  // namespace mw3server::detail
