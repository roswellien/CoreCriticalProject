#include "server/round_world_weapons.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "gamez/zdeclient/zdec_crater.h"
#include "gamez/zweapon/zweapon.h"
#include "mech3/mech.h"
#include "mech3/mech_collide.h"
#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"
#include "mech3/weapon.h"
#include "mech3/zai_target.h"

namespace mech3 {
void hit_globals_init(bool network);
void node_world_cached(void* node, float out[3]);
}  // namespace mech3

namespace mw3server::detail {
namespace {

using mech3::Mech;
using mech3::Weapon;
using mech3::WeaponManager;
using NetEvent = void (*)(mech3::Handle owner, int32_t kind, Weapon* weapon);

// The reticle keeps a lock for 3.5 s after the target has left the range. The
// half second more is for the way from the pilot to here.
constexpr int kMaxStepsOutOfRange = 4 * znet::kDedicatedStepsPerSecond;

struct PlaceWeapons {
  Mech* mech = nullptr;
  // Of the pilot's presses, those that the mech has carried out.
  std::array<uint8_t, znet::kPilotCommandCount> presses_done = {};
  int steps_out_of_lock_range = kMaxStepsOutOfRange;  // nothing was in range yet
  std::array<uint8_t, znet::kDedicatedMaxWeapons> shots = {};
  std::array<bool, znet::kDedicatedMaxWeapons> is_beam_counted = {};
};

struct WeaponsState {
  bool is_begun = false;
  std::array<PlaceWeapons, znet::kDedicatedPlaces> places;
  NetEvent game_net_event = nullptr;  // what our count_shot() replaced
  std::vector<znet::DedicatedCrater> craters;
  size_t history_read = 0;  // of the game's own list of craters
};
WeaponsState g_state;

WeaponManager& weapons_of(const Mech& mech) { return *static_cast<WeaponManager*>(mech.ammo); }

// The game's own numbers for these keys (Mech::command).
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
  }
  return 0;
}

// The game calls this for each projectile, and for a beam when it starts, in
// every step that it lasts, and when it ends.
void count_shot(mech3::Handle owner, int32_t kind, Weapon* weapon) {
  if (g_state.game_net_event) g_state.game_net_event(owner, kind, weapon);
  for (PlaceWeapons& place : g_state.places) {
    const auto slot = static_cast<size_t>(weapon->slot);
    if (place.mech != owner || slot >= place.shots.size()) continue;
    const bool is_beam = weapon->is_beam();
    const bool is_beam_on = is_beam && weapon->is_firing();
    const bool is_new_shot = !is_beam || (is_beam_on && !place.is_beam_counted[slot]);
    if (is_new_shot) ++place.shots[slot];
    place.is_beam_counted[slot] = is_beam_on;
  }
}

znet::DedicatedCrater crater_from(uint32_t material, float radius, const float position[3]) {
  znet::DedicatedCrater crater;
  crater.material = material;
  crater.position = {position[0], position[1], position[2]};
  crater.radius = std::fabs(radius);
  return crater;
}

void take_new_craters() {
  constexpr int32_t kCraterEntry = 1;  // the others are quicksand, which no shot makes
  const std::vector<zdec::HistoryEntry>& history = zdec::craters().history;
  for (; g_state.history_read < history.size(); ++g_state.history_read) {
    const zdec::HistoryEntry& entry = history[g_state.history_read];
    if (entry.type != kCraterEntry) continue;
    // The words of a zwep::CraterOrder, with the ground as its index in the map.
    float radius = 0;
    float position[3] = {};
    std::memcpy(&radius, &entry.words[5], sizeof(radius));
    std::memcpy(position, &entry.words[6], sizeof(position));
    g_state.craters.push_back(crater_from(entry.words[2], radius, position));
  }
}

// Asked before each crater; 0 forbids it. A crater that the pilots cannot be
// told of must not exist here either.
int may_make_crater(const zwep::CraterOrder* order) {
  take_new_craters();  // one step can make several
  const float position[3] = {order->at.x, order->at.y, order->at.z};
  const bool is_valid = crater_from(0, order->radius, position).is_valid();
  return is_valid && g_state.craters.size() < znet::kDedicatedMaxCraters ? 1 : 0;
}

constexpr int kDestroyed = 10;  // Mech::anim_state

uint32_t bit_of(uint32_t slot) { return 1u << slot; }

// Brings the selected group and its current weapon to what the pilot has in its
// own cockpit. Here a selection makes group 0 and group 1 has the rest:
// how a pilot spreads the other weapons makes no difference to the world.
void select_weapons(WeaponManager* weapons, const znet::DedicatedControls& wanted) {
  const auto wanted_mode = static_cast<int32_t>(wanted.fire_mode);
  if (weapons->mode != wanted_mode) {
    weapons->mode = wanted_mode;
    weapons->release();  // as the game does when a player changes it
  }

  const uint32_t all_weapons = bit_of(weapons->count) - 1;
  const uint32_t wanted_group = wanted.selected_weapons & all_weapons;
  if (wanted_group == 0) return;
  uint32_t selected_group = 0;
  if (const mech3::WeaponGroup* group = weapons->group_ptr()) {
    for (uint32_t i = 0; i < group->count; ++i) {
      selected_group |= bit_of(static_cast<uint32_t>(group->weapons[i]->slot));
    }
  }
  if (wanted_group != selected_group) {
    weapons->release();
    for (mech3::WeaponGroup* group : weapons->groups) {
      group->count = 0;
      group->current = -1;
      group->current_weapon = nullptr;
    }
    for (uint32_t slot = 0; slot < weapons->count; ++slot) {
      Weapon* weapon = weapons->weapons[slot];
      weapon->group = (wanted_group & bit_of(slot)) != 0 ? 0 : 1;
      weapons->groups[weapon->group]->add(weapon);
    }
    weapons->group = 0;
  }

  const bool is_in_group = wanted.current_weapon < weapons->count &&
                           (wanted_group & bit_of(wanted.current_weapon)) != 0;
  if (!is_in_group) return;
  Weapon* wanted_weapon = weapons->weapons[wanted.current_weapon];
  if (weapons->current() != wanted_weapon) {
    weapons->release();
    weapons->group_ptr()->select(wanted_weapon);
  }
}

// The game takes the aim from a player who points behind its mech's body
// (Mech::aim_at), but not in the cockpit view, where the body can be turned far
// away from the torso. The torso's own front holds for all views.
bool is_in_front_of_torso(const Mech& mech, const std::array<float, 3>& point) {
  float torso_at[3] = {};
  mech3::node_world_cached(mech.torso->node, torso_at);
  const mech3::Vec3& front = mech.torso->front;
  const float ahead = (point[0] - torso_at[0]) * front.x + (point[1] - torso_at[1]) * front.y +
                      (point[2] - torso_at[2]) * front.z;
  return ahead >= mech.torso->half_depth;
}

mech3::Vec3f point_ahead_of_torso(const Mech& mech) {
  constexpr float kDistance = 1000.0f;  // about as far as weapons reach
  float torso_at[3] = {};
  mech3::node_world_cached(mech.torso->node, torso_at);
  const mech3::Vec3& front = mech.torso->front;
  return {torso_at[0] + front.x * kDistance, torso_at[1] + front.y * kDistance,
          torso_at[2] + front.z * kDistance};
}

float longest_lock_range(const WeaponManager& weapons) {
  float longest = 0;
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    const Weapon& weapon = *weapons.weapons[slot];
    if ((weapon.def->flags & zwep::kLockOn) != 0) longest = std::max(longest, weapon.max_range());
  }
  return longest;
}

// The pilot's reticle finds the lock, which this world does not have. It checks
// only that such a lock can exist.
void aim_and_lock(PlaceWeapons* place, const Mech* opponent,
                  const znet::DedicatedControls& wanted) {
  Mech& mech = *place->mech;
  WeaponManager& weapons = weapons_of(mech);
  if (wanted.has_aim && is_in_front_of_torso(mech, wanted.aim)) {
    const mech3::Vec3f aim = {wanted.aim[0], wanted.aim[1], wanted.aim[2]};
    weapons.set_aim(&aim);
  } else {
    // The weapons fire at the last aim even when it is not valid any more, and
    // those of the torso in every direction. So it must be in front of the mech.
    const mech3::Vec3f ahead = point_ahead_of_torso(mech);
    weapons.set_aim(&ahead);
    weapons.set_aim(nullptr);
  }

  mech3::ai::Contact* target = nullptr;  // only what the mech's own sensors see
  for (mech3::ai::Contact* contact : mech.contacts) {
    if (mech3::collide_calls().contact_mech(contact) == opponent) target = contact;
  }
  if (!wanted.has_target) target = nullptr;
  if (mech.target != target) mech.set_target(target, false);

  const bool is_in_range = target && target->distance() < longest_lock_range(weapons);
  const int steps_out_of_range = std::min(place->steps_out_of_lock_range + 1, kMaxStepsOutOfRange);
  place->steps_out_of_lock_range = is_in_range ? 0 : steps_out_of_range;
  weapons.has_target =
      wanted.has_lock && target && place->steps_out_of_lock_range < kMaxStepsOutOfRange;
}

// One press of each key in a step at most, however many have come together.
void carry_out_presses(PlaceWeapons* place, const znet::DedicatedControls& wanted) {
  for (size_t i = 0; i < wanted.presses.size(); ++i) {
    // The counts begin again after 255. The sign tells a new press from controls
    // that are older than the last ones.
    const auto missing = static_cast<int8_t>(wanted.presses[i] - place->presses_done[i]);
    if (missing <= 0) continue;
    ++place->presses_done[i];
    place->mech->command(command_number(static_cast<znet::PilotCommand>(i)));
  }
}

int16_t to_int16(int32_t value) {
  constexpr int32_t kLargest = std::numeric_limits<int16_t>::max();
  return static_cast<int16_t>(std::clamp(value, -1, kLargest));
}

}  // namespace

void begin_weapons(const std::array<Mech*, znet::kDedicatedPlaces>& mechs) {
  g_state = WeaponsState{};
  g_state.is_begun = true;
  for (size_t i = 0; i < mechs.size(); ++i) {
    g_state.places[i].mech = mechs[i];
    mechs[i]->invincible = false;
  }
  // The app sets these when a player hosts or joins a game. Damage is lower, and
  // legs are hurt only half as much.
  mech3::hit_globals_init(true);
  // Shots carry one mark, whether they are an enemy's of this team; the mechs'
  // anti-missile systems go by it. Without a player's mech in the world, the game
  // takes the team from here.
  mech3::world().arena_side_a_team = mechs[0]->team;
  mech3::world().arena_side_a_enemies = mechs[0]->enemies;

  g_state.game_net_event = mech3::weapon_calls().net_event;
  mech3::weapon_calls().net_event = count_shot;
  // Those that belong to the map are the same for everyone.
  g_state.history_read = zdec::craters().history.size();
  zdec::craters().veto = may_make_crater;
}

void end_weapons() {
  if (!g_state.is_begun) return;
  mech3::weapon_calls().net_event = g_state.game_net_event;
  zdec::craters().veto = nullptr;
  mech3::hit_globals_reset();
  g_state = WeaponsState{};
}

void apply_weapon_controls(size_t place_index, const znet::DedicatedControls& wanted) {
  PlaceWeapons& place = g_state.places[place_index];
  if (!place.mech->active) {
    place.mech->controls->fire = 0;
    return;
  }
  WeaponManager& weapons = weapons_of(*place.mech);
  select_weapons(&weapons, wanted);
  aim_and_lock(&place, g_state.places[1 - place_index].mech, wanted);
  // Mech::update hands both on to the weapons.
  constexpr int32_t kLeftArmSide = mech3::kLeftArm;
  weapons.dedicated_arm_side =
      wanted.arm_limit == znet::ArmLimit::kNone
          ? -1
          : kLeftArmSide + (wanted.arm_limit == znet::ArmLimit::kRightOnly ? 1 : 0);
  // The weapons themselves would fire even then. In the game, only the player's
  // trigger key does not work while the mech is shut down.
  const bool may_fire = !place.mech->is_powered_down();
  place.mech->controls->fire = wanted.is_trigger_down && may_fire ? 1 : 0;
  carry_out_presses(&place, wanted);
}

void finish_weapon_step() { take_new_craters(); }

void forget_pilot_presses(size_t place_index) {
  PlaceWeapons& place = g_state.places[place_index];
  place.presses_done = {};
  // It heats up a mech that nobody is there to cool.
  const bool has_masc_on = place.mech->active && place.mech->masc_time != 0.0f;
  if (has_masc_on) place.mech->masc(false);
}

void read_weapons_and_damage(size_t place_index, znet::DedicatedMechState* state,
                             znet::DedicatedCockpitState* cockpit) {
  using znet::DedicatedDamage;
  const PlaceWeapons& place = g_state.places[place_index];
  const Mech& mech = *place.mech;
  DedicatedDamage& damage = state->damage;
  for (size_t i = 0; i < znet::kTorsoArmourSections; ++i) {
    const float armour = mech.torso->get_armor(static_cast<int>(i));
    damage.armour[i] = DedicatedDamage::from_fraction(armour);
  }
  for (size_t i = 0; i < znet::kTorsoStructureSections; ++i) {
    const float structure = mech.torso->get_internal(static_cast<int>(i));
    damage.structure[i] = DedicatedDamage::from_fraction(structure);
  }
  const std::array<const mech3::MechPart*, znet::kLimbs> limbs = {
      mech.head, mech.arms[0], mech.arms[1], mech.legs[0], mech.legs[1]};
  for (size_t i = 0; i < limbs.size(); ++i) {
    damage.armour[znet::kTorsoArmourSections + i] =
        DedicatedDamage::from_fraction(limbs[i]->get_armor(0));
    damage.structure[znet::kTorsoStructureSections + i] =
        DedicatedDamage::from_fraction(limbs[i]->get_internal(0));
  }

  const bool is_limping = mech.limp == 0 || mech.limp == 1;
  state->limping_leg = is_limping ? static_cast<int8_t>(mech.limp) : int8_t{-1};
  state->is_powered_down = mech.is_powered_down();
  state->has_masc_on = mech.masc_time != 0.0f;
  state->has_ams_on = mech.ams && mech.ams->on;
  state->has_narc = mech.narc_time > 0.0f;
  if (mech.anim_state == kDestroyed) {
    const Mech* opponent = g_state.places[1 - place_index].mech;
    const bool was_shot = mech.attacker == opponent;  // else its own heat or missiles
    state->destroyed_by = static_cast<uint8_t>(was_shot ? 1 - place_index : place_index);
  }

  const WeaponManager& weapons = weapons_of(mech);
  state->has_aim = weapons.aim_valid;
  state->aim = weapons.aim_valid
                   ? std::array<float, 3>{weapons.aim.x, weapons.aim.y, weapons.aim.z}
                   : std::array<float, 3>{};
  state->has_lock = weapons.has_target;
  state->shots = place.shots;
  cockpit->ammo.fill(-1);
  for (uint32_t slot = 0; slot < weapons.count; ++slot) {
    const Weapon& weapon = *weapons.weapons[slot];
    const auto bit = static_cast<uint16_t>(bit_of(slot));
    if (weapon.damage >= 1.0f) state->lost_weapons |= bit;
    if (weapon.is_beam() && weapon.is_firing()) state->firing_beams |= bit;
    cockpit->ammo[slot] = to_int16(weapon.ammo());
  }
  cockpit->heat = mech.heat;
  cockpit->coolant = mech.coolant;
  cockpit->masc_seconds = mech.masc_time;
  cockpit->ams_rounds = to_int16(mech.ams ? mech.ams->rounds : 0);
}

const std::vector<znet::DedicatedCrater>& craters_made() { return g_state.craters; }

}  // namespace mw3server::detail
