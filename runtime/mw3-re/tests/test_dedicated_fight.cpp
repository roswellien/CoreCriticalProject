// Two mechs fight in the server's world, one of them driven by a real client. What
// the client shows must be what has happened there.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "client_and_world.h"
#include "mech3/app_view.h"

namespace {

constexpr float kDuelDistance = 150.0f;
constexpr int kDead = 10;  // Mech::anim_state

// Both mechs face each other. Each pilot fires in bursts, or not at all.
Scenario duel(bool first_fires, bool second_fires, int delay, int steps) {
  using namespace pilot_command;
  Scenario scenario;
  scenario.is_held = [first_fires](int step, int command) {
    return first_fires && command == kFire && step > 60 && step % 20 < 10;
  };
  // The second group holds the long-range weapons; the fire mode's key goes from
  // one after the other to one alone to all together.
  scenario.presses = {{20, kSecondGroup}, {22, kFireMode}, {24, kFireMode}};
  scenario.steps = steps;
  scenario.has_answers = true;
  scenario.delay = delay;
  scenario.duel_distance = kDuelDistance;
  scenario.second = [second_fires](int step, const DedicatedWorldState& state,
                                   SteppedWorldOrder* order) {
    order->second_aims_by_itself = true;
    const bool is_cool = state.cockpits[1].heat < 0.4f;  // or it would blow itself up
    order->controls[1].is_trigger_down = second_fires && is_cool && step > 80 && step % 20 < 10;
    // The first pilot's weapons.
    order->controls[1].fire_mode = order->controls[0].fire_mode;
    order->controls[1].selected_weapons = order->controls[0].selected_weapons;
    order->controls[1].current_weapon = order->controls[0].current_weapon;
  };
  return scenario;
}

bool is_same(const znet::DedicatedDamage& a, const znet::DedicatedDamage& b) {
  return a.armour == b.armour && a.structure == b.structure;
}

int left_of(const znet::DedicatedDamage& damage) {
  int sum = 0;
  for (uint8_t part : damage.armour) sum += part;
  for (uint8_t part : damage.structure) sum += part;
  return sum;
}

// What the client shows in each step, against the answer that it has got by then.
struct Differences {
  int own_damage = 0;
  int other_damage = 0;
  int cockpit = 0;
  int steps = 0;
};

using Look = std::function<void(int, const ScriptedPilot&, const DedicatedWorldState&)>;

Comparison fight(Scenario scenario, Differences* differences, const Look& look = nullptr) {
  std::vector<DedicatedWorldState> states;
  scenario.look = [&, delay = scenario.delay](int step, const ScriptedPilot& pilot,
                                              const DedicatedWorldState& state) {
    if (look) look(step, pilot, state);
    states.push_back(state);
    const int answered = step - delay;
    if (answered < 1) return;
    const DedicatedWorldState& answer = states[static_cast<size_t>(answered - 1)];
    DedicatedMechState own, other;
    EXPECT(pilot.read_mech(&own));
    // Parts of a wreck that nobody has hit can differ: the server's mech lost its
    // torso in one blow of its own heat, and here it takes the damage.
    const bool is_over = answer.mechs[0].motion == kDead || answer.mechs[1].motion == kDead;
    if (is_over) return;
    ++differences->steps;
    if (!is_same(own.damage, answer.mechs[0].damage)) ++differences->own_damage;
    if (!pilot.read_other_mech(kOtherId, &other) ||
        !is_same(other.damage, answer.mechs[1].damage)) {
      ++differences->other_damage;
    }
    if (pilot.read_cockpit().ammo != state.cockpits[0].ammo) ++differences->cockpit;
  };
  const Comparison result = compare(scenario);
  if (result.server.empty()) return result;
  const DedicatedWorldState& end = result.server.back();
  std::printf("  %d steps, of 4845 left %d and %d, heat %.3f/%.3f, %zu craters; steps that differ: "
              "own damage %d, other damage %d, ammunition %d\n",
              differences->steps, left_of(end.mechs[0].damage), left_of(end.mechs[1].damage),
              result.drive.cockpit.back().heat, end.cockpits[0].heat, result.craters,
              differences->own_damage, differences->other_damage, differences->cockpit);
  return result;
}
}  // namespace

TEST(dedicated_fight_both_fire) {
  if (!have_game()) return;
  Differences differences;
  const Comparison result = fight(duel(true, true, 4, 900), &differences);
  if (result.server.empty()) return;
  EXPECT(differences.own_damage == 0 && differences.other_damage == 0);
  EXPECT(differences.cockpit == 0);
  constexpr int kWhole = (11 + 8) * 255;
  EXPECT(left_of(result.server.back().mechs[0].damage) < kWhole);
  EXPECT(left_of(result.server.back().mechs[1].damage) < kWhole);
}

// Without a new mech, the pilot watches the rest of the round from outside.
TEST(dedicated_fight_own_mech_is_destroyed) {
  if (!have_game()) return;
  Differences differences;
  Scenario scenario = duel(false, true, 4, 600);
  scenario.blows = {{60, {0, Misfortune::kTorsoNearlyGone}}};
  int own_death = 0;  // in steps
  int camera_at_the_end = -1;
  const auto count = [&](int step, const ScriptedPilot& pilot, const DedicatedWorldState&) {
    DedicatedMechState own;
    if (own_death == 0 && pilot.read_mech(&own) && own.motion == kDead) own_death = step;
    camera_at_the_end = mech3::program_view_camera_id();
  };
  const Comparison result = fight(scenario, &differences, count);
  if (result.server.empty()) return;
  const auto server_death = std::find_if(
      result.server.begin(), result.server.end(),
      [](const DedicatedWorldState& state) { return state.mechs[0].destroyed_by == 1; });
  EXPECT(server_death != result.server.end());
  const auto server_step = static_cast<int>(server_death - result.server.begin()) + 1;
  std::printf("  destroyed at step %d, here at %d\n", server_step, own_death);
  EXPECT(own_death >= server_step && own_death <= server_step + scenario.delay + 1);
  constexpr int kWatchingCamera = 4;
  EXPECT(camera_at_the_end == kWatchingCamera);
  EXPECT(differences.own_damage == 0 && differences.other_damage == 0);
}

TEST(dedicated_fight_other_mech_is_destroyed) {
  if (!have_game()) return;
  Differences differences;
  Scenario scenario = duel(true, false, 4, 600);
  scenario.blows = {{60, {1, Misfortune::kTorsoNearlyGone}}};
  bool is_wreck_here = false;
  const auto watch = [&](int, const ScriptedPilot& pilot, const DedicatedWorldState&) {
    DedicatedMechState other;
    is_wreck_here = pilot.read_other_mech(kOtherId, &other) && other.motion == kDead;
  };
  const Comparison result = fight(scenario, &differences, watch);
  if (result.server.empty()) return;
  EXPECT(result.server.back().mechs[1].destroyed_by == 0);
  EXPECT(is_wreck_here);
  EXPECT(differences.own_damage == 0 && differences.other_damage == 0);
}
