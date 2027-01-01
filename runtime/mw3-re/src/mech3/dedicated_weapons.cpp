#include "mech3/dedicated_weapons.h"

#include "mech3/mech3_interp.h"
#include "mech3/mech_collide.h"
#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"
#include "mech3/weapon.h"
#include "mech3/zai_target.h"

namespace mech3 {
void node_world_cached(void* node, float out[3]);

namespace {
WeaponManager& weapons_of(const Mech& mech) { return *static_cast<WeaponManager*>(mech.ammo); }

constexpr int32_t kLeftArmSide = kLeftArm;
constexpr int32_t kRightArmSide = kRightArm;

// Torso::front is as seen from the mech's body, so it turns with that.
Vec3 torso_front_in_the_world(const Mech& mech) {
  const Vec3& front = mech.torso->front;
  const float* body = mech.transform;
  return {front.x * body[0] + front.y * body[3] + front.z * body[6],
          front.x * body[1] + front.y * body[4] + front.z * body[7],
          front.x * body[2] + front.y * body[5] + front.z * body[8]};
}

// The game takes the aim from a player who points behind its mech's body
// (Mech::aim_at), but not in the cockpit view, where the body can be turned far
// away from the torso. The torso's own front holds for all views.
bool is_in_front_of_torso(const Mech& mech, const std::array<float, 3>& point) {
  float torso_at[3] = {};
  node_world_cached(mech.torso->node, torso_at);
  const Vec3 front = torso_front_in_the_world(mech);
  const float ahead = (point[0] - torso_at[0]) * front.x + (point[1] - torso_at[1]) * front.y +
                      (point[2] - torso_at[2]) * front.z;
  return ahead >= mech.torso->half_depth;
}

Vec3f point_ahead_of_torso(const Mech& mech) {
  constexpr float kDistance = 1000.0f;  // about as far as weapons reach
  float torso_at[3] = {};
  node_world_cached(mech.torso->node, torso_at);
  const Vec3 front = torso_front_in_the_world(mech);
  return {torso_at[0] + front.x * kDistance, torso_at[1] + front.y * kDistance,
          torso_at[2] + front.z * kDistance};
}
}  // namespace

int32_t command_number(znet::PilotCommand command) {
  switch (command) {
    case znet::PilotCommand::kAlphaStrike:
      return 0x39;
    case znet::PilotCommand::kToggleAms:
      return 0x3a;
    case znet::PilotCommand::kJettisonAmmo:
      return 0x3b;
    case znet::PilotCommand::kTogglePower:
      return 0x3f;
    case znet::PilotCommand::kOverrideShutdown:
      return 0x40;
    case znet::PilotCommand::kFlushCoolant:
      return 0x41;
    case znet::PilotCommand::kToggleMasc:
      return 0x6e;
    case znet::PilotCommand::kGetUp:
      return 0x44;
  }
  return 0;
}

ai::Contact* contact_of(const Mech& mech, const Mech* opponent) {
  if (opponent == nullptr || collide_calls().contact_mech == nullptr) return nullptr;
  for (ai::Contact* contact : mech.contacts) {
    if (collide_calls().contact_mech(contact) == opponent) return contact;
  }
  return nullptr;
}

bool is_shot_of_another(const Mech& ams_mech, const zwep::Projectile& shot) {
  return shot.owner != ams_mech.node;
}

void read_dedicated_weapon_controls(const Mech& mech, const DedicatedOpponentMechs& opponents,
                                    znet::DedicatedControls* controls) {
  const WeaponManager& weapons = weapons_of(mech);
  controls->is_trigger_down = mech.controls->fire != 0;
  controls->has_aim = weapons.aim_valid;
  controls->aim = {};
  if (weapons.aim_valid) controls->aim = {weapons.aim.x, weapons.aim.y, weapons.aim.z};
  controls->target_place = znet::kNoPlace;
  for (size_t place = 0; place < opponents.size() && mech.target != nullptr; ++place) {
    const bool is_target = mech.target == contact_of(mech, opponents[place]);
    if (is_target) controls->target_place = static_cast<uint8_t>(place);
  }
  controls->has_lock = controls->target_place != znet::kNoPlace && weapons.has_target;
  controls->fire_mode = static_cast<znet::FireMode>(weapons.mode);
  const int32_t side = weapons.arm_side();
  controls->arm_limit = side == kLeftArmSide    ? znet::ArmLimit::kLeftOnly
                        : side == kRightArmSide ? znet::ArmLimit::kRightOnly
                                                : znet::ArmLimit::kNone;
  controls->selected_weapons = 0;
  controls->current_weapon = znet::kNoWeapon;
  const WeaponGroup* group = weapons.group_ptr();
  if (group == nullptr) return;
  for (uint32_t i = 0; i < group->count; ++i) {
    controls->selected_weapons |= static_cast<uint16_t>(1u << group->weapons[i]->slot);
  }
  if (group->current_weapon != nullptr) {
    controls->current_weapon = static_cast<uint8_t>(group->current_weapon->slot);
  }
}

void apply_dedicated_weapon_controls(Mech& mech, const znet::DedicatedControls& wanted) {
  WeaponManager& weapons = weapons_of(mech);
  if (wanted.has_aim && is_in_front_of_torso(mech, wanted.aim)) {
    const Vec3f aim = {wanted.aim[0], wanted.aim[1], wanted.aim[2]};
    weapons.set_aim(&aim);
  } else {
    // The weapons fire at the last aim even when it is not valid any more, and
    // those of the torso in every direction. So it must be in front of the mech.
    const Vec3f ahead = point_ahead_of_torso(mech);
    weapons.set_aim(&ahead);
    weapons.set_aim(nullptr);
  }
  // Mech::update hands both on to the weapons.
  switch (wanted.arm_limit) {
    case znet::ArmLimit::kNone:
      weapons.dedicated_arm_side = -1;
      break;
    case znet::ArmLimit::kLeftOnly:
      weapons.dedicated_arm_side = kLeftArmSide;
      break;
    case znet::ArmLimit::kRightOnly:
      weapons.dedicated_arm_side = kRightArmSide;
      break;
  }
  // The weapons themselves would fire even then. In the game, only the player's
  // trigger key does not work while the mech is shut down.
  const bool may_fire = !mech.is_powered_down();
  mech.controls->fire = wanted.is_trigger_down && may_fire ? 1 : 0;
}

}  // namespace mech3
