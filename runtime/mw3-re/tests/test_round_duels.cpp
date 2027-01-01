// Fights in the dedicated server's own world: what the pilots' controls can make
// the weapons do there, and what they cannot. All through RoundWorld::step(), the
// only way into it for a client's message.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>

#include "check.h"
#include "gamez/zdeclient/zdec_crater.h"
#include "mech3/mech.h"
#include "mech3/mech3_interp.h"
#include "mech3/mech_control.h"
#include "mech3/mech_net.h"
#include "mech3/mech_parts.h"
#include "mech3/sensors.h"
#include "mech3/weapon.h"
#include "server/round_rules.h"
#include "server/round_world.h"

namespace mech3 {
bool mech_world_position(void* mech, float out[3]);
void node_world_cached(void* node, float out[3]);
}  // namespace mech3

namespace {

using mech3::Mech;
using znet::DedicatedControls;
using znet::PilotCommand;

constexpr int kStepsPerSecond = znet::kDedicatedStepsPerSecond;
constexpr float kHalfTurn = 3.14159265f;
constexpr float kDuelDistance = 150.0f;
// The sensors still see a mech there, but no weapon can lock onto it.
constexpr float kBeyondLockRange = 900.0f;
// Dry ground that takes craters, which most of the map does not. The first start
// place is in water, where mechs cool down eight times faster.
constexpr std::array<float, 3> kDryGround = {-3171.0f, -31.0f, -1461.0f};

// Two mechs face to face. The first one, the shooter, aims at the second one's
// torso unless a test says otherwise.
struct Duel {
  mw3server::RoundWorld world;
  std::array<DedicatedControls, znet::kDedicatedPlaces> controls;
  Mech* shooter = nullptr;
  Mech* target = nullptr;
  bool aims_by_itself = true;
  bool stays_cool = false;  // for tests that are not about the heat

  explicit Duel(const char* scratch_name, float distance = kDuelDistance) {
    const std::filesystem::path scratch = std::filesystem::path(MW3_TEST_TMP) / scratch_name;
    std::error_code ignored;
    std::filesystem::remove_all(scratch, ignored);
    mw3server::RoundWorldConfig config;
    config.game_dir = MW3_GAME_DIR;
    config.scratch_dir = scratch;
    config.pilot_ids = {11, 22};
    const mw3server::WorldResult result = world.load(config);
    EXPECT(result == mw3server::WorldResult::kOk);
    if (result != mw3server::WorldResult::kOk) return;
    shooter = world.pilots()[0].mech;
    target = world.pilots()[1].mech;
    aims_by_itself = false;
    run(kStepsPerSecond);
    put_target_at(distance);
    run(kStepsPerSecond);
    aims_by_itself = true;
  }

  bool is_ready() const { return world.is_loaded(); }

  // In front of the shooter, or behind it for a negative distance.
  void put_target_at(float distance) {
    float from[3] = {};
    mech3::mech_world_position(shooter, from);
    const float yaw = 2.0f * std::atan2(shooter->orientation[2], shooter->orientation[0]);
    const float at[3] = {from[0] - std::sin(yaw) * distance, from[1],
                         from[2] - std::cos(yaw) * distance};
    target->set_place(at, yaw + kHalfTurn);
    target->collider.place(target->transform);
  }

  // 150 m from the middle of the dry ground, looking at it.
  void put_shooter_on_dry_ground() {
    const float at[3] = {kDryGround[0], kDryGround[1] + 2.0f, kDryGround[2] + 150.0f};
    shooter->set_place(at, 0.0f);
    shooter->collider.place(shooter->transform);
    step();
  }

  static std::array<float, 3> torso_of(const Mech& mech) {
    std::array<float, 3> at = {};
    mech3::node_world_cached(mech.torso->node, at.data());
    return at;
  }

  void step() {
    if (aims_by_itself) {
      controls[0].has_aim = true;
      controls[0].aim = torso_of(*target);
    }
    if (stays_cool) shooter->heat = 0;
    world.step(controls);
  }
  void run(int steps) {
    for (int i = 0; i < steps; ++i) step();
  }
  // Pulls the trigger again and again, as chain fire needs it.
  void fire(int steps) {
    for (int i = 0; i < steps; ++i) {
      controls[0].is_trigger_down = i % 10 < 5;
      step();
    }
    controls[0].is_trigger_down = false;
    step();
  }
  void press(PilotCommand command) {
    ++controls[0].presses[static_cast<size_t>(command)];
    step();
  }

  mech3::WeaponManager& weapons() { return *static_cast<mech3::WeaponManager*>(shooter->ammo); }
  uint16_t all_weapons() { return static_cast<uint16_t>((1u << weapons().count) - 1); }
  void select_all_for_group_fire() {
    controls[0].selected_weapons = all_weapons();
    controls[0].current_weapon = 0;
    controls[0].fire_mode = znet::FireMode::kGroup;
  }
  int shots_fired() const {
    const znet::DedicatedWorldState state = world.state();
    int sum = 0;
    for (uint8_t count : state.mechs[0].shots) sum += count;
    return sum;
  }
};

bool is_untouched(const znet::DedicatedMechState& mech) {
  const auto is_whole = [](uint8_t part) { return part == 255; };
  return std::all_of(mech.damage.armour.begin(), mech.damage.armour.end(), is_whole) &&
         std::all_of(mech.damage.structure.begin(), mech.damage.structure.end(), is_whole);
}

bool have_game() {
  std::error_code ignored;
  const bool is_there = std::filesystem::is_regular_file(
      std::filesystem::path(MW3_GAME_DIR) / "Mech3Msg.dll", ignored);
  if (!is_there) std::printf("  skipped: no local game files\n");
  return is_there;
}

}  // namespace

// The original lowers all damage in multiplayer games, and halves it for legs.
TEST(round_duel_has_the_damage_of_network_games) {
  if (!have_game()) return;
  mech3::hit_globals_reset();
  const float single_player_scale = mech3::interp_globals().damage_scale;
  {
    Duel duel("duel_values");
    EXPECT(mech3::interp_globals().damage_scale == 0.0052f);
    EXPECT(mech3::hit_globals().leg_scale == 0.5f);
    EXPECT(mech3::hit_globals().limp_structure == 0.35f);
  }
  EXPECT(mech3::interp_globals().damage_scale == single_player_scale);
  EXPECT(mech3::hit_globals().leg_scale == 1.0f);
}

TEST(round_duel_ends_with_a_wreck_that_stays) {
  if (!have_game()) return;
  Duel duel("duel_wreck");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  EXPECT(is_untouched(duel.world.state().mechs[1]));
  duel.select_all_for_group_fire();

  constexpr int kLongestFight = 180 * kStepsPerSecond;
  int steps = 0;
  bool was_hurt_first = false;
  while (steps < kLongestFight && duel.world.state().mechs[1].destroyed_by == znet::kNoPlace) {
    duel.fire(20), steps += 21;
    was_hurt_first = was_hurt_first || !is_untouched(duel.world.state().mechs[1]);
  }
  const znet::DedicatedWorldState at_death = duel.world.state();
  EXPECT(was_hurt_first && steps < kLongestFight);
  EXPECT(at_death.mechs[1].destroyed_by == 0);
  EXPECT(at_death.mechs[0].destroyed_by == znet::kNoPlace);
  EXPECT(is_untouched(at_death.mechs[0]));

  // Its pilot can do nothing more, nor can another one that takes the place.
  const int shots_of_wreck = at_death.mechs[1].shots[0];
  duel.world.set_pilot(1, 33);
  duel.controls[1].is_trigger_down = true;
  duel.controls[1].throttle = 32767;
  duel.controls[1].presses.fill(5);
  duel.run(20 * kStepsPerSecond);
  const znet::DedicatedWorldState later = duel.world.state();
  EXPECT(later.mechs[1].pilot_id == 33 && later.mechs[1].destroyed_by == 0);
  EXPECT(later.mechs[1].shots[0] == shots_of_wreck);
  const float dx = later.mechs[1].position[0] - at_death.mechs[1].position[0];
  const float dz = later.mechs[1].position[2] - at_death.mechs[1].position[2];
  EXPECT(std::hypot(dx, dz) < 10.0f);
}

// Only the hit that destroys a mech is a kill. The original has forgotten earlier ones.
TEST(round_duel_an_earlier_hit_is_no_kill) {
  if (!have_game()) return;
  Duel duel("duel_earlier_hit");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.select_all_for_group_fire();
  int hits = 0;
  for (int i = 0; i < 2 * kStepsPerSecond; ++i) {
    const znet::DedicatedDamage before = duel.world.state().mechs[1].damage;
    duel.controls[0].is_trigger_down = i % 10 < 5;
    duel.step();
    const znet::DedicatedDamage after = duel.world.state().mechs[1].damage;
    if (before.armour == after.armour) continue;
    ++hits;
    // Known in the next step too: the mech may fall or overheat because of the hit.
    EXPECT(duel.target->attacker == duel.shooter);
  }
  EXPECT(hits > 0);
  duel.controls[0].is_trigger_down = false;
  duel.run(5 * kStepsPerSecond);  // until the last shot has landed
  const znet::DedicatedMechState hurt = duel.world.state().mechs[1];
  EXPECT(!is_untouched(hurt) && hurt.destroyed_by == znet::kNoPlace);

  const float outside_the_arena[3] = {-3000.0f, 0.0f, 0.0f};
  duel.target->set_place(outside_the_arena, 0.0f);
  duel.run(2);
  EXPECT(duel.world.state().mechs[1].destroyed_by == 1);  // by itself
}

// The original makes a destroyed player's mech anew in its old memory. This does it
// many times in a round that goes on, while the other mech keeps firing at it.
TEST(round_duel_mechs_come_back_again_and_again) {
  if (!have_game()) return;
  Duel duel("duel_respawn");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.select_all_for_group_fire();
  constexpr int kLives = 301;  // the last one is the shooter's, which is full again then
  int longest_fall = 0;
  for (int life = 0; life < kLives; ++life) {
    const size_t place = life % 3 == 0 ? 0 : 1;
    Mech* mech = duel.world.pilots()[place].mech;
    duel.put_target_at(kDuelDistance);
    duel.fire(20);
    mech->torso->destroy(0, 1);
    duel.controls[1 - place] = duel.controls[0];
    duel.controls[1 - place].is_trigger_down = true;
    duel.controls[1 - place].has_aim = true;
    duel.controls[1 - place].aim = Duel::torso_of(*mech);
    Mech* const opponent = duel.world.pilots()[1 - place].mech;
    int falling_steps = 0;
    uint32_t steps_at_rest = 0;
    while (steps_at_rest < mw3server::RoundRules::kStepsUntilRespawn && falling_steps < 1000) {
      opponent->heat = 0;
      duel.step();
      if (duel.world.is_wreck_at_rest(place)) ++steps_at_rest;
      else ++falling_steps;
    }
    longest_fall = std::max(longest_fall, falling_steps);
    EXPECT(duel.world.state().mechs[place].destroyed_by != znet::kNoPlace);

    float start[3] = {}, yaw = 0;
    EXPECT(mech3::net_farthest_start({opponent}, start, &yaw));
    EXPECT(duel.world.respawn(place));
    const std::array<float, 3>& at = duel.world.pilots()[place].spawn_position;
    constexpr float kLargestOffset = 100.0f;  // net_spawn_offset()
    EXPECT(std::hypot(at[0] - start[0], at[2] - start[2]) < kLargestOffset);
    EXPECT(!duel.world.is_wreck_at_rest(place));
    duel.step();
    const znet::DedicatedMechState state = duel.world.state().mechs[place];
    EXPECT(state.destroyed_by == znet::kNoPlace && is_untouched(state));
    duel.controls[1 - place].is_trigger_down = false;
  }
  std::printf("  the longest fall took %d steps\n", longest_fall);
  // Otherwise the longest wait allowed would cut a normal fall short.
  using mw3server::RoundRules;
  EXPECT(longest_fall <
         static_cast<int>(RoundRules::kMostStepsUntilRespawn - RoundRules::kStepsUntilRespawn));

  // A mech that has come back can be shot at and destroyed like the first one.
  duel.put_shooter_on_dry_ground();
  duel.put_target_at(kDuelDistance);
  const auto is_target_destroyed = [&] {
    return duel.world.state().mechs[1].destroyed_by == 0;
  };
  for (int i = 0; i < 200 && !is_target_destroyed(); ++i) duel.fire(20);
  EXPECT(is_target_destroyed());
}

// RoundRules brings a mech back at the latest after a fixed time, even one that is on its
// feet again. So a mech that still walks and fires must be replaceable too.
TEST(round_duel_a_mech_still_in_action_can_be_made_anew) {
  if (!have_game()) return;
  Duel duel("duel_respawn_active");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.select_all_for_group_fire();
  const size_t entities_before = mech3::ai::entity_list().size();
  for (int life = 0; life < 20; ++life) {
    duel.put_target_at(kDuelDistance);
    duel.fire(20);
    duel.controls[0].is_trigger_down = true;
    duel.controls[0].throttle = 32767;
    duel.run(1 + life);  // another moment of the shots each time
    EXPECT(duel.world.state().mechs[0].destroyed_by == znet::kNoPlace);
    EXPECT(duel.world.respawn(0));
    duel.step();
    const znet::DedicatedMechState state = duel.world.state().mechs[0];
    EXPECT(state.destroyed_by == znet::kNoPlace && is_untouched(state));
    EXPECT(mech3::ai::entity_list().size() == entities_before);  // neither lost nor listed twice
    duel.controls[0].is_trigger_down = false;
    duel.controls[0].throttle = 0;
  }
  const int shots_before = duel.shots_fired();
  duel.put_target_at(kDuelDistance);
  duel.run(kStepsPerSecond);
  duel.fire(20);
  EXPECT(duel.shots_fired() != shots_before);
}

TEST(round_duel_counts_shots_and_uses_up_ammunition) {
  if (!have_game()) return;
  Duel duel("duel_counts");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.run(kStepsPerSecond);
  EXPECT(duel.shots_fired() == 0);  // no trigger, no shot

  for (uint32_t slot = 0; slot < duel.weapons().count; ++slot) {
    const mech3::Weapon& weapon = *duel.weapons().weapons[slot];
    duel.controls[0].selected_weapons = static_cast<uint16_t>(1u << slot);
    duel.controls[0].current_weapon = static_cast<uint8_t>(slot);
    const znet::DedicatedWorldState before = duel.world.state();
    duel.controls[0].is_trigger_down = true;
    duel.step();
    duel.controls[0].is_trigger_down = false;
    duel.run(2 * kStepsPerSecond);
    const znet::DedicatedWorldState after = duel.world.state();
    const int shots = after.mechs[0].shots[slot] - before.mechs[0].shots[slot];
    const int used = before.cockpits[0].ammo[slot] - after.cockpits[0].ammo[slot];
    std::printf("  weapon %u: %d shots, %d rounds used\n", slot, shots, used);
    EXPECT(shots >= 1);
    if (weapon.is_beam()) EXPECT(shots == 1);
    EXPECT(after.mechs[0].firing_beams == 0);
  }
}

// However a client sends its trigger, the weapons need their time to reload.
TEST(round_duel_cannot_fire_faster_than_the_weapons_reload) {
  if (!have_game()) return;
  Duel duel("duel_rate");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  const mech3::WeaponManager& weapons = duel.weapons();
  uint32_t slot = 0;  // any laser that fires single beams
  while (slot < weapons.count && !weapons.weapons[slot]->is_beam()) ++slot;
  EXPECT(slot < weapons.count);
  if (slot >= weapons.count) return;
  const mech3::Weapon& laser = *weapons.weapons[slot];
  DedicatedControls& controls = duel.controls[0];
  controls.selected_weapons = static_cast<uint16_t>(1u << slot);
  controls.current_weapon = static_cast<uint8_t>(slot);

  // One shot shows how long it takes to recharge.
  controls.is_trigger_down = true;
  duel.step();
  controls.is_trigger_down = false;
  int steps_per_shot = 1;
  do {
    duel.step();
    ++steps_per_shot;
  } while (laser.ready() < 1.0f && steps_per_shot < 1000);
  EXPECT(steps_per_shot > kStepsPerSecond && steps_per_shot < 1000);

  constexpr int kSteps = 20 * kStepsPerSecond;
  const int most_shots = kSteps / steps_per_shot + 1;
  for (int trigger_pattern = 0; trigger_pattern < 3; ++trigger_pattern) {
    const uint8_t before = duel.world.state().mechs[0].shots[slot];
    for (int i = 0; i < kSteps; ++i) {
      controls.is_trigger_down = trigger_pattern == 0 || i % 2 == 0;
      controls.selected_weapons = static_cast<uint16_t>(1u << slot);
      // Regrouping again and again does not help either.
      if (trigger_pattern == 2 && i % 4 < 2) controls.selected_weapons = duel.all_weapons();
      duel.step();
    }
    const uint8_t after = duel.world.state().mechs[0].shots[slot];
    controls.is_trigger_down = false;
    duel.run(2 * steps_per_shot);
    const int shots = static_cast<uint8_t>(after - before);
    std::printf("  pattern %d: %d shots, at most %d\n", trigger_pattern, shots, most_shots);
    EXPECT(shots >= most_shots / 2 && shots <= most_shots);
  }
}

// Whichever way the mech faces.
TEST(round_duel_takes_the_aim_in_every_direction) {
  if (!have_game()) return;
  Duel duel("duel_directions");
  if (!duel.is_ready()) return;
  duel.aims_by_itself = false;
  duel.controls[0].has_aim = true;
  constexpr int kDirections = 8;
  for (int i = 0; i < kDirections; ++i) {
    const float yaw = 2.0f * kHalfTurn * static_cast<float>(i) / kDirections;
    const float at[3] = {kDryGround[0], kDryGround[1] + 2.0f, kDryGround[2]};
    duel.shooter->set_place(at, yaw);
    duel.shooter->collider.place(duel.shooter->transform);
    const std::array<float, 3> torso = Duel::torso_of(*duel.shooter);
    const float ahead_x = -std::sin(yaw) * kDuelDistance;
    const float ahead_z = -std::cos(yaw) * kDuelDistance;
    duel.controls[0].aim = {torso[0] + ahead_x, torso[1], torso[2] + ahead_z};
    duel.step();
    EXPECT(duel.world.state().mechs[0].has_aim);
    duel.controls[0].aim = {torso[0] - ahead_x, torso[1], torso[2] - ahead_z};
    duel.step();
    EXPECT(!duel.world.state().mechs[0].has_aim);
  }
}

// Not even at a point that was in front of the mech when it aimed at it.
TEST(round_duel_does_not_fire_backwards) {
  if (!have_game()) return;
  Duel duel("duel_backwards");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.select_all_for_group_fire();
  duel.step();
  EXPECT(duel.world.state().mechs[0].has_aim);

  // Past its target, so that its old aim is behind it.
  float at[3] = {};
  mech3::mech_world_position(duel.shooter, at);
  const std::array<float, 3> target_at = Duel::torso_of(*duel.target);
  at[0] += 2.0f * (target_at[0] - at[0]);
  at[2] += 2.0f * (target_at[2] - at[2]);
  const float yaw =
      2.0f * std::atan2(duel.shooter->orientation[2], duel.shooter->orientation[0]);
  duel.shooter->set_place(at, yaw);
  duel.shooter->collider.place(duel.shooter->transform);
  for (bool claims_an_aim : {true, false}) {
    duel.aims_by_itself = claims_an_aim;
    duel.controls[0].has_aim = claims_an_aim;
    const int shots_before = duel.shots_fired();
    duel.fire(5 * kStepsPerSecond);
    EXPECT(duel.shots_fired() > shots_before);
    EXPECT(!duel.world.state().mechs[0].has_aim);
    EXPECT(is_untouched(duel.world.state().mechs[1]));
  }
}

// A mech finishes its stride before it shuts down. It fires nothing meanwhile.
TEST(round_duel_fires_nothing_while_it_powers_down) {
  if (!have_game()) return;
  Duel duel("duel_powers_down");
  if (!duel.is_ready()) return;
  duel.select_all_for_group_fire();
  duel.controls[0].throttle = 32767;
  duel.run(3 * kStepsPerSecond);
  duel.press(PilotCommand::kTogglePower);
  EXPECT(duel.shooter->is_powered_down());
  duel.fire(3 * kStepsPerSecond);
  EXPECT(duel.shots_fired() == 0);
}

TEST(round_duel_obeys_each_press_once) {
  if (!have_game()) return;
  Duel duel("duel_presses");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  const auto is_down = [&] { return duel.world.state().mechs[0].is_powered_down; };
  EXPECT(!is_down());
  duel.press(PilotCommand::kTogglePower);
  duel.run(kStepsPerSecond);  // the same count, again and again
  EXPECT(is_down());

  // Shut down, it fires nothing, not even all at once.
  duel.select_all_for_group_fire();
  duel.press(PilotCommand::kAlphaStrike);
  duel.fire(kStepsPerSecond);
  EXPECT(duel.shots_fired() == 0);
  // Nor does it walk.
  const std::array<float, 3> shut_down_at = duel.world.state().mechs[0].position;
  duel.controls[0].throttle = 32767;
  duel.run(2 * kStepsPerSecond);
  duel.controls[0].throttle = 0;
  const std::array<float, 3> still_at = duel.world.state().mechs[0].position;
  EXPECT(std::hypot(still_at[0] - shut_down_at[0], still_at[2] - shut_down_at[2]) < 0.1f);

  // Controls from before the press
  const DedicatedControls newest = duel.controls[0];
  duel.controls[0].presses[static_cast<size_t>(PilotCommand::kTogglePower)] = 0;
  duel.run(10);
  EXPECT(is_down());
  duel.controls[0] = newest;
  duel.press(PilotCommand::kTogglePower);
  duel.run(5 * kStepsPerSecond);
  EXPECT(!is_down());

  // Another pilot counts from zero, and nothing of the last one's is repeated.
  duel.world.set_pilot(0, 44);
  duel.controls[0].presses = {};
  duel.run(kStepsPerSecond);
  EXPECT(!is_down());

  // The counts begin again after 255.
  if (duel.shooter->ams) {
    const bool was_on = duel.world.state().mechs[0].has_ams_on;
    for (int i = 0; i < 257; ++i) duel.press(PilotCommand::kToggleAms);
    EXPECT(duel.world.state().mechs[0].has_ams_on != was_on);
  }
}

TEST(round_duel_overheats_and_can_cool_down) {
  if (!have_game()) return;
  Duel duel("duel_heat");
  if (!duel.is_ready()) return;
  duel.put_shooter_on_dry_ground();
  duel.select_all_for_group_fire();
  duel.fire(kStepsPerSecond);
  const float hot = duel.world.state().cockpits[0].heat;
  const float coolant = duel.world.state().cockpits[0].coolant;
  std::printf("  heat %.2f, coolant %.2f, target's heat %.2f\n", hot, coolant,
              duel.world.state().cockpits[1].heat);
  EXPECT(hot > 0.0f && duel.world.state().cockpits[1].heat < hot);
  duel.press(PilotCommand::kFlushCoolant);
  EXPECT(duel.world.state().cockpits[0].heat < hot * 0.9f);
  EXPECT(duel.world.state().cockpits[0].coolant < coolant);

  const auto is_down = [&] { return duel.world.state().mechs[0].is_powered_down; };
  for (int i = 0; i < 60 && !is_down(); ++i) duel.fire(kStepsPerSecond);
  EXPECT(is_down());  // by itself
}

// A pilot who keeps pressing the override key can go on at a heat that would
// shut the mech down.
TEST(round_duel_overrides_a_shutdown) {
  if (!have_game()) return;
  for (bool presses_override : {false, true}) {
    Duel duel("duel_override");
    if (!duel.is_ready()) return;
    duel.put_shooter_on_dry_ground();
    int steps = 0;
    while (steps < 15 * kStepsPerSecond && !duel.world.state().mechs[0].is_powered_down) {
      duel.shooter->heat = 1.0f;  // enough for the warning, not for a forced shutdown
      if (presses_override) duel.press(PilotCommand::kOverrideShutdown);
      else duel.step();
      ++steps;
    }
    std::printf("  override %d: %d steps\n", presses_override, steps);
    EXPECT((steps == 15 * kStepsPerSecond) == presses_override);
  }
}

TEST(round_duel_fires_nothing_after_its_ammunition_is_gone) {
  if (!have_game()) return;
  Duel duel("duel_ammo");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.select_all_for_group_fire();
  duel.press(PilotCommand::kJettisonAmmo);
  duel.fire(5 * kStepsPerSecond);
  const znet::DedicatedWorldState state = duel.world.state();
  for (uint32_t slot = 0; slot < duel.weapons().count; ++slot) {
    if (duel.weapons().weapons[slot]->is_beam()) continue;
    EXPECT(state.cockpits[0].ammo[slot] == 0 && state.mechs[0].shots[slot] == 0);
  }
}

TEST(round_duel_fires_only_the_selected_and_unhurt_weapons) {
  if (!have_game()) return;
  Duel duel("duel_groups");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  EXPECT(duel.weapons().count >= 3);
  DedicatedControls& controls = duel.controls[0];
  controls.fire_mode = znet::FireMode::kGroup;
  controls.selected_weapons = 0b101 | static_cast<uint16_t>(~duel.all_weapons());
  controls.current_weapon = 200;  // there is no such weapon
  duel.weapons().weapons[0]->add_damage(1.0f);
  duel.fire(3 * kStepsPerSecond);
  znet::DedicatedMechState state = duel.world.state().mechs[0];
  EXPECT(state.lost_weapons == 1);
  EXPECT(state.shots[0] == 0 && state.shots[1] == 0 && state.shots[2] > 0);

  // No weapon at all: the selection stays.
  controls.selected_weapons = 0;
  const int before = state.shots[2];
  duel.fire(3 * kStepsPerSecond);
  state = duel.world.state().mechs[0];
  EXPECT(state.shots[1] == 0 && state.shots[2] > before);
}

TEST(round_duel_fires_one_arm_when_its_pilot_looks_to_the_side) {
  if (!have_game()) return;
  for (znet::ArmLimit limit : {znet::ArmLimit::kLeftOnly, znet::ArmLimit::kRightOnly}) {
    Duel duel("duel_arms");
    if (!duel.is_ready()) return;
    duel.stays_cool = true;
    duel.select_all_for_group_fire();
    duel.controls[0].arm_limit = limit;
    duel.fire(3 * kStepsPerSecond);
    const znet::DedicatedMechState state = duel.world.state().mechs[0];
    const int arm = limit == znet::ArmLimit::kLeftOnly ? mech3::kLeftArm : mech3::kRightArm;
    for (uint32_t slot = 0; slot < duel.weapons().count; ++slot) {
      const bool is_on_that_arm = duel.weapons().weapons[slot]->firepoint->part == arm;
      if (!is_on_that_arm) EXPECT(state.shots[slot] == 0);
    }
    EXPECT(duel.shots_fired() > 0);
  }
}

TEST(round_duel_has_no_lock_before_the_target_was_in_range) {
  if (!have_game()) return;
  Duel duel("duel_far_lock", kBeyondLockRange);
  if (!duel.is_ready()) return;
  duel.controls[0].has_lock = true;
  duel.controls[0].target_place = 1;
  duel.run(5);
  EXPECT(duel.shooter->target != nullptr);
  EXPECT(duel.world.state().mechs[0].lock_place == znet::kNoPlace);
}

TEST(round_duel_locks_only_onto_a_target_that_is_there) {
  if (!have_game()) return;
  Duel duel("duel_lock");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  const auto has_lock = [&] { return duel.world.state().mechs[0].lock_place == 1; };
  duel.controls[0].has_lock = true;
  duel.run(5);
  // Claims a lock on nothing.
  EXPECT(duel.world.state().mechs[0].lock_place == znet::kNoPlace);
  duel.controls[0].target_place = 1;
  duel.run(5);
  EXPECT(has_lock());
  duel.put_target_at(kBeyondLockRange);
  duel.run(2 * kStepsPerSecond);
  EXPECT(has_lock());  // held for a while
  duel.run(4 * kStepsPerSecond);
  EXPECT(duel.shooter->target != nullptr);
  EXPECT(duel.world.state().mechs[0].lock_place == znet::kNoPlace);
}

TEST(round_duel_reports_each_crater) {
  if (!have_game()) return;
  Duel duel("duel_craters");
  if (!duel.is_ready()) return;
  duel.stays_cool = true;
  duel.aims_by_itself = false;
  duel.select_all_for_group_fire();
  duel.weapons().set_unlimited(true);
  duel.put_shooter_on_dry_ground();
  duel.run(kStepsPerSecond);
  duel.controls[0].has_aim = true;
  for (int i = 0; i < 40 && duel.world.craters().empty(); ++i) {
    const float across = static_cast<float>(i % 7) * 15.0f - 45.0f;
    duel.controls[0].aim = {kDryGround[0] + across, kDryGround[1], kDryGround[2]};
    duel.fire(kStepsPerSecond);
  }
  std::printf("  %zu craters\n", duel.world.craters().size());
  EXPECT(!duel.world.craters().empty());
  for (const znet::DedicatedCrater& crater : duel.world.craters()) {
    EXPECT(crater.is_valid());
    EXPECT(std::hypot(crater.position[0] - kDryGround[0], crater.position[2] - kDryGround[2]) <
           200.0f);
  }
}

// There are never more craters than the pilots can be told of, and the next round
// begins without any.
TEST(round_duel_has_a_limit_of_craters) {
  if (!have_game()) return;
  Duel duel("duel_crater_limit");
  if (!duel.is_ready()) return;
  zdec::CraterState& game = zdec::craters();
  zwep::CraterOrder order = {};
  order.radius = 30.0f;
  EXPECT(game.veto && game.veto(&order) != 0);
  zdec::HistoryEntry entry = {};
  entry.type = 1;
  std::memcpy(&entry.words[5], &order.radius, sizeof(order.radius));
  game.history.insert(game.history.end(), znet::kDedicatedMaxCraters, entry);
  EXPECT(game.veto && game.veto(&order) == 0);
  duel.step();
  EXPECT(duel.world.craters().size() == znet::kDedicatedMaxCraters);
  duel.world.unload();
  EXPECT(duel.world.craters().empty());
  EXPECT(!zdec::craters().veto);
}

// Whatever two hostile clients send, the world goes on and stays in its limits.
TEST(round_duel_survives_random_controls) {
  if (!have_game()) return;
  uint32_t random = 12345;
  const auto next = [&](int limit) {
    random = random * 1103515245u + 12345u;
    return static_cast<int>((random >> 16) % static_cast<uint32_t>(limit));
  };
  int deaths = 0;
  for (int run = 0; run < 4; ++run) {
    Duel duel("duel_random", 60.0f + static_cast<float>(next(300)));
    if (!duel.is_ready()) return;
    duel.aims_by_itself = false;
    for (int i = 0; i < 60 * kStepsPerSecond; ++i) {
      for (size_t place = 0; place < 2; ++place) {
        DedicatedControls& controls = duel.controls[place];
        const Mech& opponent = place == 0 ? *duel.target : *duel.shooter;
        if (next(30) == 0) {
          controls.throttle = static_cast<int16_t>(next(65535) - 32767);
          controls.turn = static_cast<int16_t>(next(65535) - 32767);
          controls.twist = static_cast<int16_t>(next(65535) - 32767);
          controls.jump = static_cast<int16_t>(next(2) * 32767);
          controls.fire_mode = static_cast<znet::FireMode>(next(3));
          controls.arm_limit = static_cast<znet::ArmLimit>(next(3));
          controls.selected_weapons = static_cast<uint16_t>(next(32768) * 2 + next(2));
          controls.current_weapon = static_cast<uint8_t>(next(256));
          controls.is_crouched = next(4) == 0;
          controls.presses[static_cast<size_t>(next(7))] = static_cast<uint8_t>(next(256));
        }
        controls.is_trigger_down = next(3) != 0;
        const uint8_t opponent_place = place == 0 ? 1 : 0;
        controls.target_place = next(8) != 0 ? opponent_place : znet::kNoPlace;
        controls.has_lock = next(8) != 0;
        controls.has_aim = next(8) != 0;
        controls.aim = Duel::torso_of(opponent);
        if (next(20) == 0) controls.aim.fill(znet::kDedicatedMaxCoordinate);
      }
      duel.step();
      if (i % 30 != 0) continue;
      znet::WireWriter writer;
      znet::write_world_state(&writer, duel.world.state());
      znet::WireReader reader(writer.b.data(), writer.b.size());
      znet::DedicatedWorldState copy;
      EXPECT(znet::read_world_state(&reader, &copy));  // only finite, possible values
    }
    for (const znet::DedicatedMechState& mech : duel.world.state().mechs) {
      deaths += mech.destroyed_by != znet::kNoPlace;
    }
  }
  std::printf("  %d of 8 mechs destroyed\n", deaths);
}
