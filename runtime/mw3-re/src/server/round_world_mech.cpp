// Mech/net-side helpers for RoundWorld. Kept in a separate translation unit
// from round_world.cpp because mw3core's mech headers define mech3::Handle as
// void*, while the app/mission headers define mech3::Handle as uint32_t.
#include <cmath>
#include <cstdint>

#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_control.h"
#include "mech3/mech_data.h"
#include "mech3/mech_lib.h"
#include "mech3/mech_net.h"
#include "mech3/mech_place.h"
#include "mech3/mech_reader.h"
#include "mech3/mission_launch.h"

namespace mw3server::detail {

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
  mech->set_place(spawn_pos, spawn_yaw);
  // Dedicated rounds have movement only so far: nothing may hurt a mech yet.
  mech->invincible = true;
  // The torso follows a pilot's controls. Without this it is an AI's, which aims.
  constexpr int32_t kPilotedTorso = 1;
  mech->torso->set_mode(kPilotedTorso);
  const bool valid_local_mech =
      mech->active && mech->collides && !mech->remote && mech->controls == controls;
  return {mech, controls, valid_local_mech};
}

void apply_controls(mech3::Mech* mech, const znet::DedicatedControls& wanted) {
  using Controls = znet::DedicatedControls;
  mech3::MechControls& controls = *mech->controls;
  controls.set_throttle(Controls::axis_to_float(wanted.throttle));
  controls.set_turn(Controls::axis_to_float(wanted.turn));
  controls.set_jump(Controls::axis_to_float(wanted.jump));
  controls.jj_strafe = Controls::axis_to_float(wanted.jets_sideways);
  controls.jj_forward = Controls::axis_to_float(wanted.jets_forward);
  controls.twist = Controls::torso_to_float(wanted.twist);
  controls.pitch = Controls::torso_to_float(wanted.pitch);
  mech->torso->absolute = wanted.torso_is_absolute;
  mech->torso->centring = static_cast<int32_t>(wanted.centring);
  // Refused, as in the game, while the mech is too fast to crouch.
  if (wanted.is_crouched != mech->crouched) mech->crouch(wanted.is_crouched);
}

// All but the position, which only the app's side can read, and the pilot's
// numbers.
znet::DedicatedMechState read_mech_state(const mech3::Mech& mech) {
  znet::DedicatedMechState state;
  state.velocity = {mech.velocity.x, mech.velocity.y, mech.velocity.z};
  state.facing_w = mech.orientation[0];
  state.facing_y = mech.orientation[2];
  state.torso_yaw = mech.torso->yaw;
  state.torso_pitch = mech.torso->pitch;
  state.throttle = mech.controls->throttle;
  state.turn = mech.controls->turn;
  state.motion = static_cast<uint8_t>(mech.anim_state);
  state.is_crouched = mech.crouched;
  return state;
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
