#include "mech3/dedicated_opponent.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <utility>

#include "gamez/zmath/zmth_vector.h"
#include "gamez/znetwork/znet_dplay.h"
#include "gamez/znetwork/znet_session.h"
#include "mech3/dedicated_damage.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/dedicated_mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_net.h"
#include "mech3/mech_parts.h"
#include "mech3/mech_reader.h"
#include "mech3/mech_skin.h"
#include "mech3/pose_correction.h"
#include "mech3/weapon.h"

namespace mech3 {
namespace {
using znet::DedicatedMechState;

// The free-for-all's sides: this pilot, and all the others.
constexpr uint32_t kOtherTeam = 2;

constexpr float kStepsPerSecond = static_cast<float>(znet::kDedicatedStepsPerSecond);
// After a longer silence, old shots are not fired all at once.
constexpr uint32_t kMaxStepsMissed = znet::kDedicatedStepsPerSecond / 2;

// Mech::action_objects
constexpr uint8_t kFallForward = 1;
constexpr uint8_t kFallBackward = 2;
constexpr uint8_t kLandOnFront = 3;
constexpr uint8_t kLandOnBack = 4;
constexpr int kDead = 10;  // Mech::anim_state

float yaw_of(const DedicatedMechState& state) {
  return 2.0f * std::atan2(state.facing_y, state.facing_w);
}

WeaponManager& weapons_of(const Mech& mech) { return *static_cast<WeaponManager*>(mech.ammo); }

NetMech* make_mech(uint32_t pilot_id, Config* config) {
  MechData* data = mech_build_hooks().mech_data(config->mech, 1);
  if (data == nullptr) return nullptr;
  auto* controls = new NetControls();
  controls->init();
  const char* name = znet::player_name(pilot_id);
  NetMech* mech = net_mech_new(pilot_id, data, controls, config,
                               name != nullptr ? name : "Pilot");
  const MechDfn* definition = mech_dfn(config->mech);
  if (definition != nullptr && definition->skins != nullptr) {
    mech_set_skin(*mech, definition->skins->resolve_selection({}));
  }
  if (net_calls().sensor_range) net_calls().sensor_range(*mech);
  return mech;
}

int16_t network_velocity(float metres_per_second) {
  constexpr float kUnitsPerMetre = 127.0f;
  constexpr float kLargest = 32767.0f;
  return static_cast<int16_t>(
      std::fmax(-kLargest, std::fmin(kLargest, metres_per_second * kUnitsPerMetre)));
}

int8_t network_axis(float value) {
  return static_cast<int8_t>(std::fmax(-1.0f, std::fmin(1.0f, value)) * 127.0f);
}

// Where the mech will be after some more time of walking and turning as it does.
struct Prediction {
  std::array<float, 3> position;
  zmth::Vec3 velocity;
  float yaw;
};
Prediction predict(const DedicatedMechState& state, float yaw_per_second, float seconds) {
  const float turn = yaw_per_second * seconds;
  const zmth::Vec3 velocity{state.velocity[0], state.velocity[1], state.velocity[2]};
  // On the way along an arc, the mech goes on the average in half of the turn.
  zmth::Quat half_turn, whole_turn;
  zmth::quat_yaw(turn * 0.5f, half_turn);
  zmth::quat_yaw(turn, whole_turn);
  zmth::Vec3 on_average, at_the_end;
  zmth::quat_rotate(half_turn, velocity, on_average);
  zmth::quat_rotate(whole_turn, velocity, at_the_end);
  return {{state.position[0] + on_average.x * seconds, state.position[1] + on_average.y * seconds,
           state.position[2] + on_average.z * seconds},
          at_the_end,
          yaw_of(state) + turn};
}

// The server's state as the message that the original game would have sent for
// this mech (net_state_message), so that its own network mech can show it.
void apply_state(NetMech& mech, const DedicatedMechState& state, const Prediction& shown,
                 bool is_first) {
  NetStateIn message;
  message.type = 0xf;
  message.size = sizeof message;
  std::memcpy(message.pos, shown.position.data(), sizeof message.pos);
  message.vel[0] = network_velocity(shown.velocity.x);
  message.vel[1] = network_velocity(shown.velocity.y);
  message.vel[2] = network_velocity(shown.velocity.z);
  message.heading = shown.yaw * 0.5f;
  message.torso[0] = state.torso_pitch;
  message.torso[1] = state.torso_yaw;
  message.throttle = network_axis(state.throttle);
  message.turn = network_axis(state.turn);

  // It aims where its torso points.
  float torso[4];
  zmth::quat_two_angles(state.torso_yaw, state.torso_pitch, torso);
  const zmth::Quat facing{state.facing_w, 0, state.facing_y, 0};
  zmth::Quat aim;
  zmth::quat_mul(facing, {torso[0], torso[1], torso[2], torso[3]}, aim);
  zmth::Vec3 direction;
  zmth::quat_rotate(aim, {0, 0, -1}, direction);
  const float ahead[3] = {0, 0, -1};
  float aim_turn[4];
  float aim_angles[3];
  zmth::quat_between(ahead, &direction.x, aim_turn);
  zmth::quat_log(aim_turn, aim_angles);
  message.aim[0] = aim_angles[0];
  message.aim[1] = aim_angles[1];
  constexpr float kAimDistance = 500.0f;
  message.range = kAimDistance;

  constexpr uint32_t kGoThereAtOnce = 1u << 0;
  constexpr int kMotionShift = 2;
  constexpr int kLimpingLegShift = 11;
  constexpr uint32_t kPoweredDown = 1u << 24;
  constexpr uint32_t kMascOn = 1u << 25;
  constexpr uint32_t kAmsOn = 1u << 26;
  constexpr uint32_t kHasNarc = 1u << 27;
  constexpr uint32_t kCrouched = 1u << 31;
  message.flags = (state.motion & 0x1fu) << kMotionShift;
  if (state.limping_leg == 1) message.flags |= 1u << kLimpingLegShift;
  if (is_first) message.flags |= kGoThereAtOnce;
  if (state.is_powered_down) message.flags |= kPoweredDown;
  if (state.has_masc_on) message.flags |= kMascOn;
  if (state.has_ams_on) message.flags |= kAmsOn;
  if (state.has_narc) message.flags |= kHasNarc;
  if (state.is_crouched) message.flags |= kCrouched;

  net_state_apply(mech, reinterpret_cast<const uint8_t*>(&message), sizeof message);
  if (is_first) net_reckon(mech, 0);
  // This mech slides down slopes by itself too. Drawn towards the server's place at the
  // same time, it could stay on one, and its own push would then grow in every step.
  mech.push = {state.push[0], 0, state.push[1]};
  if (mech.max_speed != state.top_speed) mech.set_max_speed(state.top_speed);
  if (state.has_aim) {
    const Vec3f aim_point{state.aim[0], state.aim[1], state.aim[2]};
    weapons_of(mech).set_aim(&aim_point);
  }
}
}  // namespace

void DedicatedOpponent::set_pilot(uint32_t pilot_id) {
  if (pilot_id != pilot_id_) {
    constexpr int32_t kPilotHasLeft = 0x26a;  // the original's message, with the name
    const bool has_left = pilot_id_ != 0;
    if (has_left && net_calls().hud_message) {
      net_calls().hud_message(4.0f, kPilotHasLeft, pilot_name_.c_str());
    }
    pilot_id_ = pilot_id;
    pilot_name_.clear();
  }
  if (pilot_id_ == 0) return;
  const char* name = znet::player_name(pilot_id_);
  const bool is_known = name != nullptr && *name != '\0';
  if (is_known) {
    pilot_name_ = name;
  } else if (pilot_name_.empty()) {
    pilot_name_ = "Pilot";
  }
}

bool DedicatedOpponent::show(const DedicatedMechState& state, uint32_t world_step,
                             float seconds_ahead, uint32_t lock_pilot, Mech* destroyer) {
  const bool is_new_here = mech_ == nullptr;
  // A new pilot's own mech has not come yet. There is no old one here to lie there instead.
  if (is_new_here && state.destroyed_by == znet::kByServer) return false;
  const bool has_come_back = !is_new_here && state.respawns != last_respawns_;
  if ((is_new_here || has_come_back) && !begin_life(state.pilot_id)) return false;
  // A new pilot can take over the place. The wreck of the old one's mech stays until the
  // new one's comes.
  mech_->owner = state.pilot_id;
  last_respawns_ = state.respawns;
  const bool is_first = is_new_here || has_come_back;  // of this life

  const float yaw = yaw_of(state);
  const uint32_t steps_passed = world_step - last_world_step_;
  const bool may_have_missed_some =
      is_first || world_step <= last_world_step_ || steps_passed > kMaxStepsMissed;
  float yaw_per_second = 0;
  if (!may_have_missed_some) {
    constexpr float kFastestTurn = 2.0f;  // of any mech, in radians a second
    yaw_per_second = shortest_turn(yaw - last_yaw_) * kStepsPerSecond / steps_passed;
    yaw_per_second = std::clamp(yaw_per_second, -kFastestTurn, kFastestTurn);
  }
  last_world_step_ = world_step;
  last_yaw_ = yaw;

  // The picture shows it one step later. The network mech walks by itself and is only
  // drawn towards its states, so that this makes it no later.
  const bool is_walking = state.motion < kDead && state.action == 0;
  const float seconds =
      is_walking ? std::clamp(seconds_ahead, 0.0f, kMaxSecondsAhead) + 1.0f / kStepsPerSecond : 0;
  apply_state(*mech_, state, predict(state, yaw_per_second, seconds), is_first);
  show_shots(state, lock_pilot, may_have_missed_some);
  const bool is_alive_there = state.destroyed_by == znet::kNoPlace;
  if (is_alive_there) show_falls(state);
  last_action_ = state.action;
  return take_dedicated_damage(*mech_, state, destroyer != nullptr ? destroyer : mech_) &&
         !is_first;
}

bool DedicatedOpponent::begin_life(uint32_t pilot_id) {
  const std::optional<znet::DedicatedPlaceMech> wanted = znet::dedicated_mech_of(pilot_id);
  if (!wanted.has_value()) return false;
  const bool is_same_mech = mech_ != nullptr && wanted->loadout == loadout_;
  if (!is_same_mech) {
    std::unique_ptr<Config> made;
    Config* config = config_for(wanted->loadout, &made);
    if (config == nullptr) return false;
    if (mech_ == nullptr) {
      mech_ = make_mech(pilot_id, config);
      if (mech_ == nullptr) return false;
    } else {
      mech_->owner = pilot_id;  // whose name the new one gets
      end_effects_of_old_mech(*mech_);
      net_mech_rebuild(*mech_, config);
    }
    loadout_ = wanted->loadout;
    own_config_ = std::move(made);  // the old mech used the old one until now
  } else {
    // The original's way (net_respawn_in): made again in its own memory, so that every
    // pointer to the mech stays valid. That also takes it off the list of wrecks.
    end_effects_of_old_mech(*mech_);
    net_mech_rebuild(*mech_);
  }
  mech_->set_team(kOtherTeam);
  mech_->is_hurt_by_server_only = true;
  return true;
}

void DedicatedOpponent::show_shots(const DedicatedMechState& state, uint32_t lock_pilot,
                                   bool may_have_missed_some) {
  WeaponManager& weapons = weapons_of(*mech_);
  // The game's own network shots name their target by its pilot.
  const Handle target = reinterpret_cast<Handle>(static_cast<uintptr_t>(lock_pilot));
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    const auto new_shots = static_cast<uint8_t>(state.shots[slot] - last_shots_[slot]);
    last_shots_[slot] = state.shots[slot];
    Weapon& weapon = *weapons.weapons[slot];
    const bool is_beam_on_there = (state.firing_beams >> slot & 1) != 0;
    if (weapon.is_beam() && weapon.is_firing() && !is_beam_on_there) {
      static_cast<BeamWeapon&>(weapon).stop();
    }
    if (may_have_missed_some || new_shots == 0) continue;
    // The server's weapon was ready, so this one is too.
    constexpr int32_t kPressed = 1;  // WeaponManager::state
    weapon.reload = 0;
    if (weapon.is_beam()) {
      if (weapon.bin != nullptr) weapon.bin->amount = weapon.bin->max;
      weapons.net_fire(slot, nullptr, kPressed);
      continue;
    }
    for (uint8_t i = 0; i < new_shots; ++i) weapons.net_fire(slot, target, kPressed);
  }
}

// Falling and getting up, as they begin there.
void DedicatedOpponent::show_falls(const DedicatedMechState& state) {
  const bool is_new = state.action != 0 && state.action != last_action_;
  if (is_new) {
    mech_->queue_action(state.action, true);
    if (state.action == kFallForward) mech_->queue_action(kLandOnFront, true);
    if (state.action == kFallBackward) mech_->queue_action(kLandOnBack, true);
    return;
  }
  // The state with the fall's beginning got lost, or it was before this pilot came.
  const DedicatedFall fall = dedicated_fall_of(state);
  const bool stands_here = !is_on_the_ground(*mech_) && mech_->actions.empty();
  if (fall != DedicatedFall::kNone && stands_here) {
    mech_->queue_action(fall == DedicatedFall::kForward ? kLandOnFront : kLandOnBack, true);
  }
}

void DedicatedOpponent::remove() {
  if (mech_ == nullptr) return;
  end_effects_of_old_mech(*mech_);
  zwep::kill_shots_of(mech_->node);
  if (net_calls().forget) net_calls().forget(*mech_);
  if (net_calls().free) {
    net_calls().free(mech_);
  } else {
    net_mech_delete(mech_);
  }
  *this = DedicatedOpponent{};
}

}  // namespace mech3
