#include "mech3/dedicated_mech.h"

#include <cmath>

#include "mech3/app_mech.h"
#include "mech3/blast.h"
#include "mech3/mech_anim.h"
#include "mech3/mech_build.h"
#include "mech3/mech_config.h"
#include "mech3/mech_control.h"
#include "mech3/mech_move.h"
#include "mech3/mech_reader.h"

namespace mech3 {

namespace {
// The animation that moves the mech now. Null when there is none.
MechAnim* playing_gait(const Mech& mech) {
  constexpr int kLimp = 11;
  return mech.anims[mech.limp_playing >= 0 ? kLimp : mech.anim_index];
}
}  // namespace

DedicatedMechs& dedicated_mechs() {
  static DedicatedMechs mechs;
  return mechs;
}

Config* stock_variant(MechData& data, int32_t variant) {
  if (variant < 0) return nullptr;
  Config* config = mech_data_config(data, variant);
  const bool is_stock = config != nullptr && !config->player_made && !config->training;
  return is_stock ? config : nullptr;
}

void place_dedicated_mech(Mech& mech, const float position[3], float yaw) {
  // place() puts the mech's node into the world. Outside it, the node's matrix is
  // made anew in every step without the mech's turn, and the feet then look for
  // the ground in the wrong places. It also looks for the ground below the given
  // place, which may be in the middle of a round, so the place is set again.
  mech.place(position, yaw);
  mech.set_place(position, yaw);
  // Until the round's rules hold: on the server from the first step, in a pilot's
  // game once it follows the server.
  mech.invincible = true;
  mech.in_dedicated_round = true;
}

void end_effects_of_old_mech(Mech& mech) {
  mech_stop_effects(mech);
  for (const MechPart* part : mech.parts) {
    if (part != nullptr) blasts_let_go_of(part->node);
  }
}

void apply_dedicated_controls(Mech& mech, const znet::DedicatedControls& wanted) {
  using Controls = znet::DedicatedControls;
  MechControls& controls = *mech.controls;
  controls.set_throttle(Controls::axis_to_float(wanted.throttle));
  controls.set_turn(Controls::axis_to_float(wanted.turn));
  controls.set_jump(Controls::axis_to_float(wanted.jump));
  controls.jj_strafe = Controls::axis_to_float(wanted.jets_sideways);
  controls.jj_forward = Controls::axis_to_float(wanted.jets_forward);
  controls.twist = Controls::torso_to_float(wanted.twist);
  controls.pitch = Controls::torso_to_float(wanted.pitch);
  mech.torso->absolute = wanted.torso_is_absolute;
  mech.torso->centring = static_cast<int32_t>(wanted.centring);
  // Refused, as in the game, while the mech is too fast to crouch.
  if (wanted.is_crouched != mech.crouched) mech.crouch(wanted.is_crouched);
}

znet::DedicatedMechState read_dedicated_state(const Mech& mech) {
  znet::DedicatedMechState state;
  state.velocity = {mech.velocity.x, mech.velocity.y, mech.velocity.z};
  state.push = {mech.push.x, mech.push.z};
  state.facing_w = mech.orientation[0];
  state.facing_y = mech.orientation[2];
  state.torso_yaw = mech.torso->yaw;
  state.torso_pitch = mech.torso->pitch;
  state.throttle = mech.controls->throttle;
  state.turn = mech.controls->turn;
  state.motion = static_cast<uint8_t>(mech.anim_state);
  state.action = mech.actions.empty() ? 0 : static_cast<uint8_t>(mech.actions.front());
  state.stride = dedicated_stride_of(mech);
  state.top_speed = mech.max_speed;
  state.is_crouched = mech.crouched;
  return state;
}

float dedicated_stride_of(const Mech& mech) {
  const MechAnim* gait = playing_gait(mech);
  if (gait == nullptr || gait->loop_time == 0.0f) return 0;
  const float cycles = gait->rate * gait->t / gait->loop_time;
  return cycles - std::floor(cycles);
}

void move_dedicated_stride(Mech& mech, float part) {
  MechAnim* gait = playing_gait(mech);
  const bool is_moving = gait != nullptr && gait->rate != 0.0f;
  if (is_moving) gait->t += part * gait->loop_time / gait->rate;
}

}  // namespace mech3
