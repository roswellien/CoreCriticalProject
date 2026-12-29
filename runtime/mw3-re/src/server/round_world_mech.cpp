// Mech/net-side helpers for RoundWorld. Kept in a separate translation unit
// from round_world.cpp because mw3core's mech headers define mech3::Handle as
// void*, while the app/mission headers define mech3::Handle as uint32_t.
#include <cmath>
#include <cstdint>

#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_control.h"
#include "mech3/mech_data.h"
#include "mech3/mech_dead.h"
#include "mech3/mech_lib.h"
#include "mech3/mech_net.h"
#include "mech3/mech_place.h"
#include "mech3/mech_reader.h"
#include "mech3/mission_launch.h"

namespace mw3server::detail {

// The torso follows a pilot's controls. Without this it is an AI's, which aims.
constexpr int32_t kPilotedTorso = 1;

struct SpawnOutcome {
  mech3::Mech* mech = nullptr;
  mech3::MechControls* controls = nullptr;
  bool ok = false;
};

bool read_stock_spawn_point(const char* name, float pos[3], float* yaw) {
  if (!name || !pos || !yaw) return false;
  if (!mech3::net_calls().spawn_point) return false;
  if (!mech3::net_calls().spawn_point(name, pos, yaw)) return false;
  return std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]) &&
         std::isfinite(*yaw);
}

bool verify_stock_mech_config0(int32_t roster) {
  if (roster < 0) return false;
  const mech3::MechDfn* dfn = mech3::mech_dfn(roster);
  if (!dfn || !dfn->loaded) return false;
  mech3::MechData* data = mech3::mech_data(roster, 1);
  if (!data || !data->x20) {
    if (data && data->refs > 0) --data->refs;
    return false;
  }
  const bool has_config0 = mech3::mech_data_config(*data, 0) != nullptr;
  // Balance our verification lookup so mech_create owns the exact mech refs.
  if (data->refs > 0) --data->refs;
  return has_config0;
}

SpawnOutcome spawn_local_mech(int32_t roster, const char* name, const float spawn_pos[3],
                              float spawn_yaw) {
  auto* controls = new mech3::MechControls();
  controls->init();
  mech3::Mech* mech = mech3::mech_create(roster, controls, 0, name);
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

constexpr int32_t kDestroyed = 10;  // Mech::anim_state

// The original switches a dead mech off when its fall is over (Mech::update).
bool is_wreck_at_rest(const mech3::Mech& mech) { return !mech.active; }

// As the original does it (Missions::lose): the centre torso has nothing left inside.
void destroy_outside_arena(mech3::Mech* mech) {
  if (mech->anim_state != kDestroyed) mech->torso->set_internal(0, 0);
}

void forget_last_attacker(mech3::Mech* mech) {
  if (mech->anim_state != kDestroyed) mech->attacker = nullptr;
}

// As the original does it for a destroyed player (net_pilot_respawn): made again in
// its own memory, so that every pointer to the mech stays valid.
bool respawn_local_mech(mech3::Mech* mech, mech3::Mech* opponent, const char* name, int32_t slot,
                        float* spawn_yaw) {
  mech3::MechControls* const controls = mech->controls;
  mech3::dead_mechs().remove(mech);
  mech3::mech_rebuild(*mech, mech->pilot->roster, name);

  float position[3] = {};
  if (!mech3::net_farthest_start({opponent}, position, spawn_yaw)) return false;
  mech3::net_spawn_offset(position, slot);
  mech->place(position, *spawn_yaw);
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
