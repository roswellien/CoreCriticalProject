// The mechs that pilots bring to a round of the dedicated server, and what becomes of a
// place's mech when a new pilot takes the place (#1151).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <vector>

#include "check.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_names.h"
#include "mech3/weapon.h"
#include "server/round_rules.h"
#include "server/round_world.h"

namespace {
using mw3server::RoundRules;
using mw3server::RoundWorld;
using znet::DedicatedLoadout;
using Kind = znet::DedicatedLoadoutItem::Kind;

constexpr int32_t kBushwacker = 3, kMadCat = 9, kOwens = 11, kThor = 17;

bool have_game() {
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(MW3_GAME_DIR) / "Mech3Msg.dll",
                                          ec);
}

bool load_world(RoundWorld* world, const char* scratch_name,
                const std::optional<znet::DedicatedMechWishes>& wishes) {
  mw3server::RoundWorldConfig config;
  config.game_dir = MW3_GAME_DIR;
  config.scratch_dir = std::filesystem::path(MW3_TEST_TMP) / scratch_name;
  config.pilot_ids = {11, 22};
  config.wishes = wishes;
  const bool is_loaded = world->load(config) == mw3server::WorldResult::kOk;
  EXPECT(is_loaded);
  return is_loaded;
}

// Its first weapon is gone. That is no stock variant, and less than any limit.
DedicatedLoadout without_first_weapon(int32_t roster) {
  DedicatedLoadout loadout = mech3::stock_loadout(roster, 0).value_or(DedicatedLoadout{});
  const auto is_weapon = [](const znet::DedicatedLoadoutItem& item) {
    return item.kind == Kind::kWeapon;
  };
  const auto weapon = std::find_if(loadout.items.begin(), loadout.items.end(), is_weapon);
  EXPECT(weapon != loadout.items.end());
  if (weapon != loadout.items.end()) loadout.items.erase(weapon);
  EXPECT(mech3::find_stock_variant(loadout) < 0);
  return loadout;
}

// The game mounts a TAG, which is equipment, like a weapon.
int32_t weapons_in(const DedicatedLoadout& loadout) {
  constexpr uint8_t kTag = 13;  // equip_kind
  int32_t count = 0;
  for (const znet::DedicatedLoadoutItem& item : loadout.items) {
    const bool is_tag = item.kind == Kind::kEquipment && item.id == kTag;
    if (item.kind == Kind::kWeapon || is_tag) ++count;
  }
  return count;
}

// The mech in the world is what the place says it is.
bool has_mech_of(const RoundWorld& world, size_t place, int32_t roster) {
  const mw3server::SpawnedPilot& pilot = world.pilots()[place];
  const auto& weapons = *static_cast<const mech3::WeaponManager*>(pilot.mech->ammo);
  return pilot.loadout.roster == roster && pilot.mech->pilot->roster == roster &&
         static_cast<int32_t>(weapons.count) == weapons_in(pilot.loadout);
}

bool is_destroyed(const RoundWorld& world, size_t place) {
  return world.state().mechs[place].destroyed_by != znet::kNoPlace;
}

using Controls = std::array<znet::DedicatedControls, znet::kDedicatedPlaces>;

// As the world's own process does it after each step.
bool step_by_the_rules(RoundWorld* world, RoundRules* rules,
                       const Controls& controls = {}) {
  world->step(controls);
  std::array<RoundRules::MechFate, znet::kDedicatedPlaces> fates;
  for (size_t i = 0; i < fates.size(); ++i) {
    fates[i] = {world->state().mechs[i].destroyed_by, world->is_wreck_at_rest(i)};
  }
  rules->finish_step(fates);
  for (size_t i = 0; i < fates.size(); ++i) {
    if (!rules->may_respawn(i)) continue;
    if (!world->respawn(i)) return false;
    rules->note_respawn(i);
  }
  return true;
}
}  // namespace

TEST(new_pilot_mechs_are_the_chosen_ones_or_the_replacement) {
  if (!have_game()) return;
  znet::DedicatedMechWishes wishes;
  wishes.rules.max_tons = 80;
  RoundWorld world;
  if (!load_world(&world, "new_pilots_choice", wishes)) return;
  // Nobody has said anything: the heaviest up to 80 tons, and of those the first in the list.
  for (size_t place = 0; place < 2; ++place) {
    EXPECT(has_mech_of(world, place, kMadCat) && !world.pilots()[place].is_own_choice);
    EXPECT(mech3::find_stock_variant(world.pilots()[place].loadout) == 0);
  }
  wishes.choices[0] = without_first_weapon(kThor);
  wishes.choices[1] = without_first_weapon(kBushwacker);
  world.unload();

  // Two different mechs of the pilots' own, which walk, fire and can be destroyed.
  if (!load_world(&world, "new_pilots_choice", wishes)) return;
  EXPECT(has_mech_of(world, 0, kThor) && has_mech_of(world, 1, kBushwacker));
  Controls controls;
  for (size_t i = 0; i < 2; ++i) {
    EXPECT(world.pilots()[i].is_own_choice);
    EXPECT(world.pilots()[i].loadout == *wishes.choices[i]);
    controls[i].throttle = znet::DedicatedControls::kFull;
    controls[i].fire_mode = znet::FireMode::kGroup;
    controls[i].selected_weapons = 0xffff;
    controls[i].is_trigger_down = true;
  }
  const znet::DedicatedWorldState before = world.state();
  for (int i = 0; i < 90; ++i) world.step(controls);
  const znet::DedicatedWorldState after = world.state();
  for (size_t i = 0; i < 2; ++i) {
    const std::array<float, 3>&from = before.mechs[i].position, &to = after.mechs[i].position;
    EXPECT(std::hypot(to[0] - from[0], to[2] - from[2]) > 5.0f);
    int shots = 0;
    for (const uint8_t count : after.mechs[i].shots) shots += count;
    EXPECT(shots > 0);
  }
  RoundRules rules{znet::DedicatedRules{}};
  world.pilots()[1].mech->torso->destroy(0, 1);
  for (int i = 0; i < 600 && rules.respawns(1) == 0; ++i) {
    EXPECT(step_by_the_rules(&world, &rules));
  }
  EXPECT(rules.respawns(1) == 1 && has_mech_of(world, 1, kBushwacker));
  EXPECT(world.pilots()[1].loadout == *wishes.choices[1]);  // the same one again
  world.unload();

  // What is not allowed is replaced, whatever is wrong with it.
  wishes.rules.allows_custom = false;
  wishes.choices[1] = DedicatedLoadout{};
  if (!load_world(&world, "new_pilots_choice", wishes)) return;
  for (size_t place = 0; place < 2; ++place) {
    EXPECT(has_mech_of(world, place, kMadCat) && !world.pilots()[place].is_own_choice);
  }
}

TEST(new_pilot_before_the_start_has_the_mech_at_once) {
  if (!have_game()) return;
  RoundWorld world;
  if (!load_world(&world, "new_pilots_early", znet::DedicatedMechWishes{})) return;
  const int32_t mechs_before = mech3::mechs_alive();
  const mw3server::SpawnedPilot first = world.pilots()[1];
  uint32_t pilot_id = 100;
  // Every mech of the game after every other one.
  for (int32_t roster = 0; roster < mech3::kBuiltinMechs; ++roster) {
    for (int32_t variant = 0; variant < mech3::count_stock_variants(roster); ++variant) {
      EXPECT(world.set_new_pilot(1, ++pilot_id, mech3::stock_loadout(roster, variant), false));
      const mw3server::SpawnedPilot& pilot = world.pilots()[1];
      EXPECT(pilot.pilot_id == pilot_id && pilot.is_own_choice && pilot.mech == first.mech);
      const bool is_right = has_mech_of(world, 1, roster) && !is_destroyed(world, 1);
      EXPECT(is_right);
      if (!is_right) {
        const auto& weapons = *static_cast<const mech3::WeaponManager*>(pilot.mech->ammo);
        std::printf("  chassis %d variant %d: place %d, mech %d, %d weapons of %d, destroyed %d\n",
                    roster, variant, pilot.loadout.roster, pilot.mech->pilot->roster,
                    static_cast<int>(weapons.count), weapons_in(pilot.loadout),
                    is_destroyed(world, 1));
      }
      EXPECT(std::hypot(pilot.spawn_position[0] - first.spawn_position[0],
                        pilot.spawn_position[2] - first.spawn_position[2]) < 0.01f);
    }
  }
  EXPECT(mech3::mechs_alive() == mechs_before);
  for (int i = 0; i < 60; ++i) world.step({});
  EXPECT(!is_destroyed(world, 0) && !is_destroyed(world, 1));
}

TEST(new_pilot_during_the_round_waits_and_nobody_has_a_kill) {
  if (!have_game()) return;
  RoundWorld world;
  if (!load_world(&world, "new_pilots_later", znet::DedicatedMechWishes{})) return;
  RoundRules rules{znet::DedicatedRules{}};
  for (int i = 0; i < 30; ++i) EXPECT(step_by_the_rules(&world, &rules));

  const DedicatedLoadout wanted = without_first_weapon(kOwens);
  EXPECT(world.set_new_pilot(1, 33, wanted, true));
  EXPECT(step_by_the_rules(&world, &rules));
  EXPECT(world.state().mechs[1].destroyed_by == znet::kByServer);
  EXPECT(world.state().mechs[1].pilot_id == 33 && world.pilots()[1].loadout == wanted);
  int steps = 1;
  for (; steps < 1000 && rules.respawns(1) == 0; ++steps) {
    EXPECT(step_by_the_rules(&world, &rules));
  }
  EXPECT(steps > static_cast<int>(RoundRules::kStepsUntilRespawn));
  EXPECT(rules.respawns(1) == 1 && !is_destroyed(world, 1) && has_mech_of(world, 1, kOwens));
  EXPECT(rules.board().scores[0].kills == 0 && rules.board().scores[1].suicides == 0);

  // The next one comes while the mech is a wreck already: whoever shot it keeps the kill.
  world.pilots()[1].mech->torso->destroy(0, 1);
  EXPECT(step_by_the_rules(&world, &rules));
  const uint8_t destroyer = world.state().mechs[1].destroyed_by;
  EXPECT(destroyer < znet::kDedicatedPlaces);
  EXPECT(world.set_new_pilot(1, 44, mech3::stock_loadout(kThor, 1), true));
  EXPECT(world.state().mechs[1].destroyed_by == destroyer);
  while (steps < 2000 && rules.respawns(1) == 1) {
    ++steps;
    EXPECT(step_by_the_rules(&world, &rules));
  }
  EXPECT(rules.respawns(1) == 2 && has_mech_of(world, 1, kThor));

  // Two new ones after each other: the last one's mech comes. And its destruction counts.
  EXPECT(world.set_new_pilot(1, 55, mech3::stock_loadout(kOwens, 0), true));
  EXPECT(step_by_the_rules(&world, &rules));
  EXPECT(world.set_new_pilot(1, 66, std::nullopt, true));
  while (steps < 3000 && rules.respawns(1) == 2) {
    ++steps;
    EXPECT(step_by_the_rules(&world, &rules));
  }
  EXPECT(world.pilots()[1].pilot_id == 66 && !world.pilots()[1].is_own_choice);
  EXPECT(has_mech_of(world, 1, world.pilots()[1].loadout.roster));
  world.pilots()[1].mech->torso->destroy(0, 1);
  EXPECT(step_by_the_rules(&world, &rules));
  EXPECT(world.state().mechs[1].destroyed_by != znet::kByServer);
}
