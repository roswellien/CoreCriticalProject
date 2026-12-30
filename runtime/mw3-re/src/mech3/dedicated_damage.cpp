#include "mech3/dedicated_damage.h"

#include <algorithm>
#include <array>
#include <limits>

#include "mech3/mech_parts.h"
#include "mech3/weapon.h"

namespace mech3 {
namespace {
using znet::DedicatedDamage;
using znet::DedicatedMechState;

// Mech::anim_state
constexpr int kDead = 10;
constexpr int kFalling = 11;
constexpr int kFallenBack = 12;
constexpr int kFallenFront = 13;
// Mech::action_objects
constexpr int kFallForward = 1;
constexpr int kFallBackward = 2;
constexpr int kLandOnFront = 3;
constexpr int kLandOnBack = 4;
constexpr int kGetUpFromFront = 5;
constexpr int kGetUpFromBack = 6;
constexpr int kCollapse = 8;

constexpr float kFull = 255.0f;  // DedicatedDamage's whole part

// In the order of DedicatedDamage, after the torso.
std::array<MechPart*, znet::kLimbs> limbs_of(const Mech& mech) {
  return {mech.head, mech.arms[0], mech.arms[1], mech.legs[0], mech.legs[1]};
}

bool is_limping(const Mech& mech) { return mech.limp == 0 || mech.limp == 1; }

int16_t to_int16(int32_t value) {
  constexpr int32_t kLargest = std::numeric_limits<int16_t>::max();
  return static_cast<int16_t>(std::clamp(value, -1, kLargest));
}

// While it lives, the mech can be hurt here as in any other game.
class ServersHand {
 public:
  explicit ServersHand(Mech& mech) : mech_(mech), was_set_(mech.is_hurt_by_server_only) {
    mech_.is_hurt_by_server_only = false;
  }
  ~ServersHand() { mech_.is_hurt_by_server_only = was_set_; }
  ServersHand(const ServersHand&) = delete;
  ServersHand& operator=(const ServersHand&) = delete;

 private:
  Mech& mech_;
  bool was_set_;
};

void take_section(MechPart& part, int section, uint8_t armour) {
  part.set_armor(static_cast<float>(armour) / kFull, section);
}

void take_parts(Mech& mech, const DedicatedDamage& damage) {
  // The structure first: a part that is gone keeps no armour.
  for (size_t i = 0; i < znet::kTorsoStructureSections; ++i) {
    mech.torso->set_internal(static_cast<float>(damage.structure[i]) / kFull, static_cast<int>(i));
  }
  for (size_t i = 0; i < znet::kTorsoArmourSections; ++i) {
    take_section(*mech.torso, static_cast<int>(i), damage.armour[i]);
  }
  const std::array<MechPart*, znet::kLimbs> limbs = limbs_of(mech);
  for (size_t i = 0; i < limbs.size(); ++i) {
    const uint8_t structure = damage.structure[znet::kTorsoStructureSections + i];
    limbs[i]->set_internal(static_cast<float>(structure) / kFull, 0);
    take_section(*limbs[i], 0, damage.armour[znet::kTorsoArmourSections + i]);
  }
}

void take_lost_weapons(Mech& mech, uint16_t lost_weapons) {
  auto& weapons = *static_cast<WeaponManager*>(mech.ammo);
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    Weapon& weapon = *weapons.weapons[slot];
    const bool is_lost_there = (lost_weapons >> slot & 1) != 0;
    if (is_lost_there && weapon.damage < 1.0f) weapon.add_damage(1.0f);
  }
}

// The death that the server's mech dies, before the damage makes this one die a
// death of its own choice. The game accepts no more falls after that.
void begin_death_fall(Mech& mech, const DedicatedMechState& state) {
  const bool is_down_already = !mech.actions.empty() || is_on_the_ground(mech);
  if (is_down_already) return;
  switch (state.action) {
    case kFallForward:
    case kLandOnFront:
      mech.queue_action(kFallForward, true);
      mech.queue_action(kLandOnFront, true);
      break;
    case kFallBackward:
    case kLandOnBack:
      mech.queue_action(kFallBackward, true);
      mech.queue_action(kLandOnBack, true);
      break;
    case 0:  // it has been a wreck for a while
      mech.queue_action(kCollapse, true);
      break;
    default:
      mech.queue_action(state.action, true);
      break;
  }
}
}  // namespace

void read_dedicated_damage(const Mech& mech, DedicatedMechState* state) {
  DedicatedDamage& damage = state->damage;
  for (size_t i = 0; i < znet::kTorsoStructureSections; ++i) {
    const float structure = mech.torso->get_internal(static_cast<int>(i));
    damage.structure[i] = DedicatedDamage::from_fraction(structure);
  }
  // The centre and both sides in front, then the same behind. The game keeps the armour
  // behind a side that a shot in front destroyed, but gives none back to a side without
  // structure (Torso::set_armor). So that side has none in the message either.
  for (size_t i = 0; i < znet::kTorsoArmourSections; ++i) {
    const bool is_gone = damage.structure[i % znet::kTorsoStructureSections] == 0;
    const float armour = is_gone ? 0.0f : mech.torso->get_armor(static_cast<int>(i));
    damage.armour[i] = DedicatedDamage::from_fraction(armour);
  }
  const std::array<MechPart*, znet::kLimbs> limbs = limbs_of(mech);
  for (size_t i = 0; i < limbs.size(); ++i) {
    damage.armour[znet::kTorsoArmourSections + i] =
        DedicatedDamage::from_fraction(limbs[i]->get_armor(0));
    damage.structure[znet::kTorsoStructureSections + i] =
        DedicatedDamage::from_fraction(limbs[i]->get_internal(0));
  }

  state->limping_leg = is_limping(mech) ? static_cast<int8_t>(mech.limp) : int8_t{-1};
  state->is_powered_down = mech.is_powered_down();
  state->has_masc_on = mech.masc_time != 0.0f;
  state->has_ams_on = mech.ams && mech.ams->on;
  state->has_narc = mech.narc_time > 0.0f;

  const auto& weapons = *static_cast<const WeaponManager*>(mech.ammo);
  state->lost_weapons = state->firing_beams = 0;
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    const Weapon& weapon = *weapons.weapons[slot];
    const auto bit = static_cast<uint16_t>(1u << slot);
    if (weapon.damage >= 1.0f) state->lost_weapons |= bit;
    if (weapon.is_beam() && weapon.is_firing()) state->firing_beams |= bit;
  }
}

znet::DedicatedCockpitState read_dedicated_cockpit(const Mech& mech) {
  znet::DedicatedCockpitState cockpit;
  const auto& weapons = *static_cast<const WeaponManager*>(mech.ammo);
  cockpit.ammo.fill(-1);
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    cockpit.ammo[slot] = to_int16(weapons.weapons[slot]->ammo());
  }
  cockpit.heat = mech.heat;
  cockpit.coolant = mech.coolant;
  cockpit.masc_seconds = mech.masc_time;
  cockpit.ams_rounds = to_int16(mech.ams ? mech.ams->rounds : 0);
  return cockpit;
}

bool take_dedicated_damage(Mech& mech, const DedicatedMechState& state, Mech* destroyer) {
  if (mech.anim_state == kDead || !mech.active) return false;
  const ServersHand hand(mech);
  const bool is_destroyed = state.destroyed_by != znet::kNoPlace;
  if (is_destroyed) {
    mech.attacker = destroyer;
    begin_death_fall(mech, state);
  }
  take_parts(mech, state.damage);
  take_lost_weapons(mech, state.lost_weapons);
  if (is_destroyed) {
    // Losing the head, the torso or a leg has done it already, and a leg leaves the
    // torso whole. The mech's own heat has not.
    if (mech.anim_state != kDead) mech.torso->destroy(0, 1);
    return true;
  }
  if (state.limping_leg >= 0 && !is_limping(mech)) mech.start_limp(state.limping_leg, false);
  return false;
}

DedicatedFall dedicated_fall_of(const DedicatedMechState& state) {
  switch (state.action) {
    case kFallForward:
    case kLandOnFront:
      return DedicatedFall::kForward;
    case kFallBackward:
    case kLandOnBack:
      return DedicatedFall::kBackward;
    case kGetUpFromFront:
    case kGetUpFromBack:
      return DedicatedFall::kNone;
    default:
      break;
  }
  if (state.motion == kFallenFront) return DedicatedFall::kForward;
  if (state.motion == kFallenBack) return DedicatedFall::kBackward;
  return DedicatedFall::kNone;
}

bool is_on_the_ground(const Mech& mech) {
  return mech.anim_state == kFalling || mech.anim_state == kFallenBack ||
         mech.anim_state == kFallenFront;
}

bool make_dedicated_fall(Mech& mech, DedicatedFall fall) {
  if (fall == DedicatedFall::kNone) return false;
  const ServersHand hand(mech);
  return mech.knocked_down(static_cast<int>(fall));
}

}  // namespace mech3
