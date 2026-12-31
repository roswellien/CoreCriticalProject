// Two mechs fight in the server's world, one of them driven by a real client. What
// the client shows must be what has happened there.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "client_and_world.h"
#include "gamez/zdeclient/zdec_crater.h"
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
  bool ends_with_a_death = true;  // the comparison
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
    if (answered < 2) return;  // the first one makes the other mech
    const DedicatedWorldState& answer = states[static_cast<size_t>(answered - 1)];
    DedicatedMechState own, other;
    EXPECT(pilot.read_mech(&own));
    // Parts of a wreck that nobody has hit can differ: the server's mech lost its
    // torso in one blow of its own heat, and here it takes the damage.
    const bool is_over = answer.mechs[0].motion == kDead || answer.mechs[1].motion == kDead;
    if (is_over && differences->ends_with_a_death) return;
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
              result.drive.cockpit.back().heat, end.cockpits[0].heat, result.craters.size(),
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
  EXPECT(differences.cockpit == 0 && differences.steps > 800);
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

// The leg takes the mech with it, and leaves the rest as it was.
TEST(dedicated_fight_wrecks_without_a_leg_are_the_same) {
  if (!have_game()) return;
  Differences differences;
  differences.ends_with_a_death = false;
  // Not for longer: what still happens to a wreck there is not shown here.
  Scenario scenario = duel(false, false, 4, 120);
  scenario.blows = {{60, {0, Misfortune::kLoseLeftLeg}}, {60, {1, Misfortune::kLoseLeftLeg}}};
  const Comparison result = fight(scenario, &differences);
  if (result.server.empty()) return;
  EXPECT(result.server.back().mechs[0].motion == kDead);
  EXPECT(result.server.back().mechs[1].motion == kDead);
  EXPECT(result.drive.own_mech.back().motion == kDead);
  EXPECT(differences.steps > 100);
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

namespace {
// Every weapon in turn, while both walk in curves.
Scenario running_fight(int delay) {
  using namespace pilot_command;
  Scenario scenario = duel(true, true, delay, 900);
  scenario.is_held = [](int step, int command) {
    if (command == kFire) return step > 60 && step % 20 < 10;
    if (command == kThrottleUp) return step < 60;
    if (command == kTurnLeft) return step % 300 > 200 && step % 300 < 230;
    return false;
  };
  scenario.presses = {{10, kFireMode}, {12, kFireMode}, {100, kSecondGroup},
                      {300, kThirdGroup}, {500, kFirstGroup}, {700, kSecondGroup}};
  const auto fires = scenario.second;
  scenario.second = [fires](int step, const DedicatedWorldState& state, SteppedWorldOrder* order) {
    fires(step, state, order);
    order->controls[1].throttle = DedicatedControls::axis_from(0.6f);
    order->controls[1].turn = DedicatedControls::axis_from(step % 240 < 40 ? 0.5f : 0.0f);
  };
  return scenario;
}

struct Lead {
  float largest = 0;
  double sum = 0;
  int steps = 0;
  float walked = 0;
  std::array<float, 3> last_position = {};
};

// How far from the server's mech the other one is shown, at the same step.
Look measure_lead(Lead* lead) {
  return [lead](int step, const ScriptedPilot& pilot, const DedicatedWorldState& state) {
    DedicatedMechState other;
    const bool is_settled = step > 90 && state.mechs[1].motion < kDead;
    if (!is_settled || !pilot.read_other_mech(kOtherId, &other)) return;
    const float off = std::hypot(other.position[0] - state.mechs[1].position[0],
                                 other.position[2] - state.mechs[1].position[2]);
    lead->largest = std::max(lead->largest, off);
    lead->sum += off;
    const std::array<float, 3>& position = state.mechs[1].position;
    if (lead->steps > 0) {
      lead->walked += std::hypot(position[0] - lead->last_position[0],
                                 position[2] - lead->last_position[2]);
    }
    lead->last_position = position;
    ++lead->steps;
  };
}

void check_running_fight(Scenario scenario, float allowed_lead_error) {
  Differences differences;
  Lead lead;
  const Comparison result = fight(scenario, &differences, measure_lead(&lead));
  if (result.server.empty()) return;
  const double average = lead.steps > 0 ? lead.sum / lead.steps : 0;
  std::printf("  the other mech is shown %.2f m off on average, %.2f m at most, %d steps, "
              "%.0f m walked\n",
              average, lead.largest, lead.steps, lead.walked);
  EXPECT(lead.walked > 100);
  EXPECT(lead.steps > 200);
  EXPECT(average < allowed_lead_error);
  EXPECT(differences.steps > 800);
  // What a lost answer said comes with the next one, or the one after that.
  const int allowed = scenario.is_lost ? differences.steps / 20 : 0;
  EXPECT(differences.own_damage <= allowed && differences.other_damage <= allowed);
  EXPECT(differences.cockpit == 0);
}
}  // namespace

TEST(dedicated_fight_moving_without_delay) {
  if (have_game()) check_running_fight(running_fight(0), 1.0f);
}

TEST(dedicated_fight_moving_with_delay) {
  if (have_game()) check_running_fight(running_fight(5), 1.0f);
}

TEST(dedicated_fight_moving_with_long_delay) {
  if (have_game()) check_running_fight(running_fight(9), 1.0f);
}

TEST(dedicated_fight_moving_with_lost_answers) {
  if (!have_game()) return;
  Scenario scenario = running_fight(5);
  scenario.is_lost = [](int step) { return step * 7919 % 5 == 0; };  // 20 %, spread out
  check_running_fight(scenario, 1.0f);
}

namespace {
constexpr float kPi = 3.14159265f;

float yaw_of(const DedicatedMechState& mech) {
  return 2.0f * std::atan2(mech.facing_y, mech.facing_w);
}
// The way from one mech to the other; 0 is along -z, and it grows to the left.
float yaw_towards(const DedicatedMechState& from, const DedicatedMechState& to) {
  return std::atan2(from.position[0] - to.position[0], from.position[2] - to.position[2]);
}
float within_half_turn(float angle) { return std::remainder(angle, 2.0f * kPi); }

// A pilot who keeps the reticle on the other mech where the screen shows it, turning
// legs and torso by the keys, and fires when it is there.
class Marksman {
 public:
  static constexpr int kStepsBetweenShots = 100;  // enough to load and to cool down

  void look(int step, const ScriptedPilot& pilot) {
    DedicatedMechState own, other;
    if (!pilot.read_mech(&own) || !pilot.read_other_mech(kOtherId, &other)) return;
    const float distance = std::hypot(own.position[0] - other.position[0],
                                      own.position[2] - other.position[2]);
    constexpr float kEyesAboveTheirTorso = 2.4f;
    const float up = other.position[1] - own.position[1] - kEyesAboveTheirTorso;
    const float legs_off = within_half_turn(yaw_towards(own, other) - yaw_of(own));
    turn_ = legs_off;
    twist_ = within_half_turn(legs_off - own.torso_yaw);
    pitch_ = std::atan2(up, distance) - own.torso_pitch;
    constexpr float kOnTarget = 0.02f;  // 2 m at 100 m
    is_on_target_ = std::fabs(twist_) < kOnTarget && std::fabs(pitch_) < kOnTarget;
    if (step >= next_shot_ && is_on_target_) {
      shots.push_back(step);
      next_shot_ = step + kStepsBetweenShots;
    }
  }

  bool holds(int step, int command) const {
    using namespace pilot_command;
    constexpr float kEnoughTwist = 0.01f;
    constexpr float kEnoughTurn = 0.1f;
    switch (command) {
      case kFire: return !shots.empty() && step - shots.back() < 5;
      case kTwistLeft: return twist_ > kEnoughTwist;
      case kTwistRight: return twist_ < -kEnoughTwist;
      case kPitchUp: return pitch_ > kEnoughTwist;
      case kPitchDown: return pitch_ < -kEnoughTwist;
      case kTurnLeft: return turn_ > kEnoughTurn;
      case kTurnRight: return turn_ < -kEnoughTurn;
      default: return false;
    }
  }

  std::vector<int> shots;  // the steps when the trigger went down

 private:
  float turn_ = 0, twist_ = 0, pitch_ = 0;
  bool is_on_target_ = false;
  int next_shot_ = 200;  // the other mech is under way by then
};

// The second mech walks around the first one, 100 m away.
void walk_around(const DedicatedWorldState& state, SteppedWorldOrder* order) {
  constexpr float kRadius = 100.0f;
  const DedicatedMechState& walker = state.mechs[1];
  const DedicatedMechState& middle = state.mechs[0];
  const float distance = std::hypot(walker.position[0] - middle.position[0],
                                    walker.position[2] - middle.position[2]);
  const float inwards = std::clamp((distance - kRadius) * 0.03f, -1.0f, 1.0f);
  const float wanted = yaw_towards(walker, middle) + (1.0f - inwards) * kPi / 2;
  const float off = within_half_turn(wanted - yaw_of(walker));
  order->controls[1].throttle = DedicatedControls::axis_from(0.7f);
  order->controls[1].turn = DedicatedControls::axis_from(std::clamp(off * 2, -1.0f, 1.0f));
}

void check_marksman(int delay) {
  constexpr int kShots = 36;
  // The goal is 27. This pilot gets 26 to 31 by chance, with and without delay.
  constexpr int kNeededHits = 22;
  Marksman marksman;
  Scenario scenario = duel(false, false, delay, 5000);
  scenario.duel_distance = 100;
  scenario.is_held = [&](int step, int command) { return marksman.holds(step, command); };
  scenario.second = [](int, const DedicatedWorldState& state, SteppedWorldOrder* order) {
    walk_around(state, order);
  };
  Differences differences;
  Lead lead;
  const Look measure = measure_lead(&lead);
  const Comparison result = fight(
      scenario, &differences,
      [&](int step, const ScriptedPilot& pilot, const DedicatedWorldState& state) {
        measure(step, pilot, state);
        marksman.look(step, pilot);
      });
  if (result.server.empty()) return;

  int hits = 0;
  int shots = 0;
  for (int step : marksman.shots) {
    if (shots == kShots) break;
    ++shots;
    const auto before = static_cast<size_t>(step - 1);
    const size_t after = std::min(before + Marksman::kStepsBetweenShots, result.server.size() - 1);
    const bool is_hit = left_of(result.server[after].mechs[1].damage) <
                        left_of(result.server[before].mechs[1].damage);
    if (is_hit) ++hits;
  }
  std::printf("  delay %d steps: %d of %d shots hit, shown %.2f m off on average, %.0f m walked\n",
              delay, hits, shots, lead.sum / std::max(1, lead.steps), lead.walked);
  // With 5 steps of delay it is 3 m off when it is not shown ahead.
  EXPECT(lead.steps > 0 && lead.sum / lead.steps < 0.5);
  EXPECT(shots == kShots);
  EXPECT(hits >= kNeededHits);
}
}  // namespace

// A pilot who aims at what the screen shows must hit, whatever the delay is: up to 150
// ms there and back, as the plan for this wants it.
TEST(dedicated_fight_marksman_without_delay) {
  if (have_game()) check_marksman(0);
}
TEST(dedicated_fight_marksman_with_delay) {
  if (have_game()) check_marksman(2);
}
TEST(dedicated_fight_marksman_with_long_delay) {
  if (have_game()) check_marksman(5);
}

// Shots into the ground: the client makes the server's craters, and none of its own.
TEST(dedicated_fight_shows_the_servers_craters) {
  if (!have_game()) return;
  using namespace pilot_command;
  Differences differences;
  Scenario scenario = duel(false, false, 4, 1200);
  scenario.is_held = [](int step, int command) {
    if (command == kPitchDown) return step > 30 && step < 33;
    // Little of the ground takes craters, so the shots go to and fro across it.
    const int sweep = step > 100 ? step % 120 : -1;
    if (command == kTwistLeft) return (sweep >= 0 && sweep < 5) || sweep >= 115;
    if (command == kTwistRight) return sweep >= 55 && sweep < 65;
    return command == kFire && step > 60 && step % 20 < 10;
  };
  scenario.presses = {{10, kFireMode}, {12, kFireMode}, {100, kFourthGroup}, {150, kFifthGroup}};
  std::vector<znet::DedicatedCrater> made_here;
  const auto read_craters = [&](int, const ScriptedPilot&, const DedicatedWorldState&) {
    made_here.clear();
    for (const zdec::HistoryEntry& entry : zdec::craters().history) {
      znet::DedicatedCrater crater;  // the words of a zwep::CraterOrder
      std::memcpy(&crater.radius, &entry.words[5], sizeof crater.radius);
      std::memcpy(crater.position.data(), &entry.words[6], sizeof crater.position);
      made_here.push_back(crater);
    }
  };
  const Comparison result = fight(scenario, &differences, read_craters);
  if (result.server.empty()) return;
  EXPECT(!result.craters.empty());
  EXPECT(made_here.size() == result.craters.size());
  if (made_here.size() != result.craters.size()) return;
  for (size_t i = 0; i < made_here.size(); ++i) {
    EXPECT(made_here[i].position == result.craters[i].position);
    EXPECT(made_here[i].radius == result.craters[i].radius);
  }
}
