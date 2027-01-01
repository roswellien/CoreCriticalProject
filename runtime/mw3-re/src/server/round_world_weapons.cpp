#include "server/round_world_weapons.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zdeclient/zdec_crater.h"
#include "gamez/zweapon/zweapon.h"
#include "mech3/dedicated_damage.h"
#include "mech3/dedicated_weapons.h"
#include "mech3/mech.h"
#include "mech3/mech_collide.h"
#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"
#include "mech3/weapon.h"
#include "mech3/zai_target.h"

#include "server/round_world_mech.h"

namespace mech3 {
void hit_globals_init(bool network);
}  // namespace mech3

namespace mw3server::detail {
namespace {

using mech3::Mech;
using mech3::Weapon;
using mech3::WeaponManager;
using NetEvent = void (*)(mech3::Handle owner, int32_t kind, Weapon* weapon);

constexpr int kDestroyed = 10;  // Mech::anim_state

// The reticle keeps a lock for 3.5 s after the target has left the range. The
// half second more is for the way from the pilot to here.
constexpr int kMaxStepsOutOfRange = 4 * znet::kDedicatedStepsPerSecond;

struct PlaceWeapons {
  Mech* mech = nullptr;  // null for a place that has not had a pilot yet
  bool is_taken_out = false;  // the server has destroyed it, and nobody else
  // The mech's pilot has left, so what its last shots do is nobody's kill.
  bool has_lost_pilot = false;
  // Of the pilot's presses, those that the mech has carried out.
  std::array<uint8_t, znet::kPilotCommandCount> presses_done = {};
  const Mech* last_opponent = nullptr;  // the last one that was targeted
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
  zcls::Node* after_mechs = nullptr;  // runs forget_attackers() in each step
};
WeaponsState g_state;

WeaponManager& weapons_of(const Mech& mech) { return *static_cast<WeaponManager*>(mech.ammo); }

// The original forgets who has hit the player's mech at the end of each player tick
// (0x0041aba0). That is after the mechs have moved and before this step's shots land.
// So a mech that falls or overheats counts as a kill only right after a hit, and not
// because of one from minutes ago.
void forget_attackers(zcls::Node*) {
  for (PlaceWeapons& place : g_state.places) {
    if (place.mech == nullptr) continue;
    const bool is_wreck = place.mech->anim_state == kDestroyed;  // it keeps its destroyer
    if (!is_wreck) place.mech->attacker = nullptr;
  }
}

// Every mech is every other one's enemy here, so an anti-missile system may shoot down
// all missiles but its own mech's.
bool is_shot_of_another(const Mech& ams_mech, const zwep::Projectile& shot) {
  return shot.owner != ams_mech.node;
}

// The mechs are updated by the game's list 2 and the shots by its list 3. Here a new
// node goes to the front of its list, so before the shots.
zcls::Node* run_between_mechs_and_shots(zcls::NodeAction action) {
  constexpr int32_t kListOfShots = 3;
  zcls::Node* node = zcls::object3d_create();
  zcls::node_set_priority(node, kListOfShots);
  zcls::node_set_action(node, action);
  return node;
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
  if (!is_valid || g_state.craters.size() >= znet::kDedicatedMaxCraters) return 0;
  // The weapon has rolled these two, but only the radius is sent, as in the
  // original's games. The pilots' craters have the usual shape, so must this one.
  zwep::CraterOrder usual;
  zdec::crater_defaults(&usual);
  auto* changed = const_cast<zwep::CraterOrder*>(order);  // so does the original's veto
  changed->points = usual.points;
  changed->depth = usual.depth;
  return 1;
}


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
void find_lock(PlaceWeapons* place, const znet::DedicatedControls& wanted) {
  Mech& mech = *place->mech;
  WeaponManager& weapons = weapons_of(mech);
  // Only what the mech's own sensors see, which is never the mech itself.
  const bool is_place = wanted.target_place < g_state.places.size();
  const Mech* opponent = is_place ? g_state.places[wanted.target_place].mech : nullptr;
  mech3::ai::Contact* target =
      opponent != nullptr ? mech3::contact_of(mech, opponent) : nullptr;
  if (mech.target != target) mech.set_target(target, false);
  if (target != nullptr && place->last_opponent != opponent) {
    place->last_opponent = opponent;
    place->steps_out_of_lock_range = kMaxStepsOutOfRange;
  }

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
    place->mech->command(mech3::command_number(static_cast<znet::PilotCommand>(i)));
  }
}

}  // namespace

void begin_weapons(const std::array<Mech*, znet::kDedicatedPlaces>& mechs) {
  g_state = WeaponsState{};
  g_state.is_begun = true;
  for (size_t i = 0; i < mechs.size(); ++i) {
    if (mechs[i] != nullptr) add_mech(i, mechs[i]);
  }
  // The app sets these when a player hosts or joins a game. Damage is lower, and
  // legs are hurt only half as much.
  mech3::hit_globals_init(true);
  mech3::world().is_enemy_shot = is_shot_of_another;

  g_state.game_net_event = mech3::weapon_calls().net_event;
  mech3::weapon_calls().net_event = count_shot;
  // Those that belong to the map are the same for everyone.
  g_state.history_read = zdec::craters().history.size();
  zdec::craters().veto = may_make_crater;
  g_state.after_mechs = run_between_mechs_and_shots(forget_attackers);
}

void add_mech(size_t place, Mech* mech) {
  g_state.places[place].mech = mech;
  mech->invincible = false;
}

void end_weapons() {
  if (!g_state.is_begun) return;
  mech3::world().is_enemy_shot = nullptr;
  zcls::node_set_action(g_state.after_mechs, nullptr);
  zcls::node_delete(g_state.after_mechs);
  mech3::weapon_calls().net_event = g_state.game_net_event;
  zdec::craters().veto = nullptr;
  mech3::hit_globals_reset();
  g_state = WeaponsState{};
}

void apply_weapon_controls(size_t place_index, const znet::DedicatedControls& wanted) {
  PlaceWeapons& place = g_state.places[place_index];
  if (place.mech == nullptr) return;
  if (!place.mech->active) {
    place.mech->controls->fire = 0;
    place.presses_done = wanted.presses;  // a wreck obeys none, nor does the next mech
    return;
  }
  WeaponManager& weapons = weapons_of(*place.mech);
  select_weapons(&weapons, wanted);
  find_lock(&place, wanted);
  mech3::apply_dedicated_weapon_controls(*place.mech, wanted);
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

std::vector<Mech*> standing_opponents_of(size_t place_index) {
  std::vector<Mech*> opponents;
  for (size_t i = 0; i < g_state.places.size(); ++i) {
    Mech* mech = g_state.places[i].mech;
    if (i != place_index && mech != nullptr && mech->active) opponents.push_back(mech);
  }
  return opponents;
}

void take_out(size_t place_index) {
  PlaceWeapons& place = g_state.places[place_index];
  place.has_lost_pilot = true;
  if (place.mech->anim_state == kDestroyed) return;  // somebody has the kill already
  place.is_taken_out = true;
  destroy_mech(place.mech);
}

void begin_new_life(size_t place_index) {
  PlaceWeapons& place = g_state.places[place_index];
  place.is_taken_out = false;
  place.has_lost_pilot = false;
  place.steps_out_of_lock_range = kMaxStepsOutOfRange;
  place.is_beam_counted = {};
}

// The place of the mech that has hit this one last, or its own: then it has died of its
// own heat or missiles. kByServer if the pilot who did it has left.
uint8_t destroyer_of(size_t place_index) {
  const Mech& victim = *g_state.places[place_index].mech;
  for (size_t i = 0; i < g_state.places.size(); ++i) {
    const PlaceWeapons& place = g_state.places[i];
    if (place.mech == nullptr || victim.attacker != place.mech) continue;
    const bool has_somebody_the_kill = i == place_index || !place.has_lost_pilot;
    return has_somebody_the_kill ? static_cast<uint8_t>(i) : znet::kByServer;
  }
  return static_cast<uint8_t>(place_index);
}

void read_weapons_and_damage(size_t place_index, znet::DedicatedMechState* state,
                             znet::DedicatedCockpitState* cockpit) {
  const PlaceWeapons& place = g_state.places[place_index];
  const Mech& mech = *place.mech;
  mech3::read_dedicated_damage(mech, state);
  if (mech.anim_state == kDestroyed) {
    state->destroyed_by = place.is_taken_out ? znet::kByServer : destroyer_of(place_index);
  }

  const WeaponManager& weapons = weapons_of(mech);
  state->has_aim = weapons.aim_valid;
  state->aim = weapons.aim_valid
                   ? std::array<float, 3>{weapons.aim.x, weapons.aim.y, weapons.aim.z}
                   : std::array<float, 3>{};
  state->has_lock = weapons.has_target;
  state->shots = place.shots;
  *cockpit = mech3::read_dedicated_cockpit(mech);
}

const std::vector<znet::DedicatedCrater>& craters_made() { return g_state.craters; }

}  // namespace mw3server::detail
