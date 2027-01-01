// Whole rounds by the original's rules: mechs come back, kills are counted, and the
// client shows what the server's world has decided.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "client_and_world.h"
#include "mech3/app_view.h"
#include "mech3/message_panel.h"

namespace {

constexpr int kDead = 10;  // Mech::anim_state
constexpr int kDelay = 4;  // in steps

znet::DedicatedRules rules_of(int kill_limit, int minutes) {
  znet::DedicatedRules rules;
  rules.kill_limit = static_cast<uint8_t>(kill_limit);
  rules.minutes = static_cast<uint8_t>(minutes);
  return rules;
}

// Nobody touches the keys; what happens is done to the mechs by the scenario.
Scenario scenario_with(const znet::DedicatedRules& rules, int steps) {
  Scenario scenario;
  scenario.is_held = [](int, int) { return false; };
  scenario.steps = steps;
  scenario.has_answers = true;
  scenario.delay = kDelay;
  scenario.rules = rules;
  return scenario;
}

bool is_same(const znet::DedicatedDamage& a, const znet::DedicatedDamage& b) {
  return a.armour == b.armour && a.structure == b.structure;
}

float distance_between(const DedicatedMechState& a, const DedicatedMechState& b) {
  return std::hypot(a.position[0] - b.position[0], a.position[1] - b.position[1],
                    a.position[2] - b.position[2]);
}

// What the client shows, against the answer that it has got by then.
struct Lives {
  std::vector<DedicatedWorldState> states;
  int own_returns = 0, other_returns = 0;
  int wrong_life = 0;   // steps with a mech here and a wreck there, or the reverse
  int wrong_damage = 0;
  int wrong_score = 0;
  float own_off = 0, other_off = 0;  // the farthest from the server's place, in metres
  int camera_at_start = -1, camera_at_end = -1;
  bool was_own_dead = false, was_other_dead = false;
  std::vector<std::string> messages;  // each once

  void look(int step, const ScriptedPilot& pilot, const DedicatedWorldState& state) {
    states.push_back(state);
    note_messages();
    const int answered = step - kDelay;
    if (answered < 2) return;  // the first one makes the other mech
    const DedicatedWorldState& answer = states[static_cast<size_t>(answered - 1)];
    DedicatedMechState own, other;
    EXPECT(pilot.read_mech(&own));
    if (!pilot.read_other_mech(kOtherId, &other)) {
      ++wrong_life;
      return;
    }
    compare_mech(own, answer.mechs[0], &was_own_dead, &own_returns, &own_off);
    compare_mech(other, answer.mechs[1], &was_other_dead, &other_returns, &other_off);
    compare_score(answer);
    camera_at_end = mech3::program_view_camera_id();
    if (camera_at_start < 0) camera_at_start = camera_at_end;
  }

  void report(const Comparison& result) const {
    std::printf("  came back %d and %d times, at most %.2f and %.2f m off; steps with a wrong "
                "life %d, damage %d, score %d; camera %d, then %d\n",
                own_returns, other_returns, own_off, other_off, wrong_life, wrong_damage,
                wrong_score, camera_at_start, camera_at_end);
    for (const std::string& message : messages) std::printf("  said: %s\n", message.c_str());
    std::printf("  lobby: %s\n", result.lobby_line.c_str());
    for (const std::string& line : result.lobby_scores) std::printf("  table: %s\n", line.c_str());
  }
  void expect_right() const {
    EXPECT(wrong_life == 0 && wrong_damage == 0 && wrong_score == 0);
    EXPECT(own_off < 1.0f && other_off < 1.0f);
  }
  bool has_said(const std::string& part) const {
    return std::any_of(messages.begin(), messages.end(), [&](const std::string& message) {
      return message.find(part) != std::string::npos;
    });
  }

 private:
  void compare_mech(const DedicatedMechState& here, const DedicatedMechState& there,
                    bool* was_dead, int* returns, float* off) {
    const bool is_dead = here.motion == kDead;
    if (*was_dead && !is_dead) ++*returns;
    *was_dead = is_dead;
    if (is_dead != (there.motion == kDead)) ++wrong_life;
    if (is_dead) return;  // parts of a wreck can differ, see test_dedicated_fight.cpp
    if (!is_same(here.damage, there.damage)) ++wrong_damage;
    *off = std::max(*off, distance_between(here, there));
  }
  void compare_score(const DedicatedWorldState& answer) {
    mech3::MultiplayerGame* game = mech3::current_pilot()->multiplayer();
    for (size_t i = 0; i < answer.mechs.size(); ++i) {
      const uint32_t pilot_id = answer.mechs[i].pilot_id;
      if (pilot_id == 0) continue;  // an empty place has no score to show
      const znet::DedicatedScore& score = answer.board.scores[i];
      const bool is_right = game->kills_of(pilot_id) == score.kills &&
                            game->deaths_of(pilot_id) == score.suicides &&
                            game->score_of(pilot_id) == score.total();
      if (!is_right && score.total() >= 0) ++wrong_score;
    }
  }
  void note_messages() {
    for (const ztwod::Text& line : mech3::message_panel()->lines) {
      const std::string text = line.text;
      const bool is_known = std::find(messages.begin(), messages.end(), text) != messages.end();
      if (!text.empty() && !is_known) messages.push_back(text);
    }
  }
};

Comparison play(Scenario scenario, Lives* lives) {
  scenario.look = [lives](int step, const ScriptedPilot& pilot, const DedicatedWorldState& state) {
    lives->look(step, pilot, state);
  };
  Comparison result = compare(scenario);
  lives->report(result);
  return result;
}
}  // namespace

// Three lives, one of them ended while the other mech is a wreck too.
TEST(dedicated_scoring_mechs_come_back) {
  if (!have_game()) return;
  Scenario scenario = scenario_with(rules_of(znet::kDedicatedNoLimit, 10), 1700);
  scenario.blows = {{60, {0, Misfortune::kLoseLeftLeg}},
                    {600, {0, Misfortune::kDestroyed}},
                    {700, {1, Misfortune::kDestroyed}}};
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  EXPECT(result.server.back().mechs[0].respawns == 2);
  EXPECT(result.server.back().mechs[1].respawns == 1);
  EXPECT(lives.own_returns == 2 && lives.other_returns == 1);
  EXPECT(lives.camera_at_end == lives.camera_at_start);
  lives.expect_right();
  EXPECT(result.lobby_line == "Round ended by the server.");
}

// Leaving the arena destroys a mech. Only the server says so, or the pilot would sit in
// a wreck that everyone else still sees standing.
TEST(dedicated_scoring_out_of_the_arena) {
  if (!have_game()) return;
  using namespace pilot_command;
  Scenario scenario = scenario_with(rules_of(znet::kDedicatedNoLimit, 10), 2400);
  scenario.is_held = [](int step, int command) {
    if (command == kThrottleUp) return step > 30 && step < 1700;
    return command == kTurnLeft && step > 60 && step < 170;  // towards the nearest edge
  };
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  const DedicatedWorldState& at_end = result.server.back();
  std::printf("  at the end at %.0f %.0f\n", at_end.mechs[0].position[0],
              at_end.mechs[0].position[2]);
  EXPECT(at_end.board.scores[0].suicides == 1 && at_end.mechs[0].respawns == 1);
  EXPECT(lives.own_returns == 1);
  EXPECT(lives.wrong_life == 0 && lives.wrong_damage == 0 && lives.wrong_score == 0);
  // Not expect_right(): on the way over the hills the client is corrected by more.
  EXPECT(distance_between(result.drive.own_mech.back(), at_end.mechs[0]) < 0.05f);
}

// A new mech must walk, turn and shoot like the server's, and keys that were pressed
// while there was none must do nothing.
TEST(dedicated_scoring_new_mech_can_be_driven) {
  if (!have_game()) return;
  using namespace pilot_command;
  Scenario scenario = scenario_with(rules_of(znet::kDedicatedNoLimit, 10), 1200);
  scenario.blows = {{60, {0, Misfortune::kLoseLeftLeg}}};
  scenario.is_held = [](int step, int command) {
    if (command == kThrottleUp) return step > 700 && step < 760;
    if (command == kTurnLeft) return step > 800 && step < 830;
    return command == kFire && step > 900 && step % 20 < 10;
  };
  scenario.presses = {{150, kPower}, {160, kSecondGroup}, {850, kSecondGroup}};
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  const DedicatedMechState& there = result.server.back().mechs[0];
  const DedicatedMechState& here = result.drive.own_mech.back();
  EXPECT(lives.own_returns == 1);
  EXPECT(!there.is_powered_down && !here.is_powered_down);
  const float off = distance_between(here, there);
  std::printf("  %.3f m off at the end\n", off);
  EXPECT(off < 0.05f);
  EXPECT(result.drive.cockpit.back().ammo == result.server.back().cockpits[0].ammo);
  EXPECT(lives.wrong_life == 0 && lives.wrong_damage == 0 && lives.wrong_score == 0);
  // It has walked away from where it came back.
  const auto came_back = std::find_if(
      result.server.begin(), result.server.end(),
      [](const DedicatedWorldState& state) { return state.mechs[0].respawns == 1; });
  EXPECT(distance_between(came_back->mechs[0], there) > 20);
}

// An answer that says "destroyed" or "back" can get lost; the next one says it again.
TEST(dedicated_scoring_with_lost_answers) {
  if (!have_game()) return;
  Scenario scenario = scenario_with(rules_of(znet::kDedicatedNoLimit, 10), 1200);
  scenario.is_lost = [](int step) { return step * 7919 % 5 == 0; };  // 20 %, spread out
  scenario.blows = {{60, {0, Misfortune::kLoseLeftLeg}}, {90, {1, Misfortune::kDestroyed}}};
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  EXPECT(lives.own_returns == 1 && lives.other_returns == 1);
  constexpr int kAFewAnswers = 6;
  EXPECT(lives.wrong_life <= kAFewAnswers && lives.wrong_score <= kAFewAnswers);
}

// The messages did not get through for the whole time of the wreck.
TEST(dedicated_scoring_a_whole_death_is_missed) {
  if (!have_game()) return;
  Scenario scenario = scenario_with(rules_of(znet::kDedicatedNoLimit, 10), 900);
  scenario.blows = {{60, {0, Misfortune::kLoseLeftLeg}}, {60, {1, Misfortune::kLoseLeftLeg}}};
  scenario.is_lost = [](int step) { return step > 50 && step < 700; };
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  EXPECT(lives.own_returns == 0 && lives.other_returns == 0);  // it was never seen dead
  EXPECT(distance_between(result.drive.own_mech.back(), result.server.back().mechs[0]) < 0.05f);
  EXPECT(is_same(result.drive.own_mech.back().damage, result.server.back().mechs[0].damage));
}

TEST(dedicated_scoring_kill_limit_and_table) {
  if (!have_game()) return;
  using namespace pilot_command;
  Scenario scenario = scenario_with(rules_of(1, 10), 400);
  scenario.duel_distance = 150;
  scenario.is_held = [](int step, int command) {
    return command == kFire && step > 60 && step % 20 < 10;
  };
  scenario.presses = {{20, kSecondGroup}, {22, kFireMode}, {24, kFireMode}};
  scenario.blows = {{60, {1, Misfortune::kTorsoNearlyGone}}};
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  const znet::DedicatedScoreboard& board = result.server.back().board;
  EXPECT(board.limit_reached == znet::DedicatedLimit::kKills && board.scores[0].kills == 1);
  EXPECT(lives.wrong_score == 0);
  EXPECT(result.lobby_line == "Round over. The kill limit was reached. You have won.");
  EXPECT(result.lobby_scores.size() == 2);
  if (result.lobby_scores.size() != 2) return;
  // The winner comes first. The scripted server gives its players no names.
  EXPECT(result.lobby_scores[0].find('1') != std::string::npos);
  EXPECT(result.lobby_scores[1].find('1') == std::string::npos);
}

// Both have killed themselves once, so neither is better.
TEST(dedicated_scoring_time_limit_and_draw) {
  if (!have_game()) return;
  constexpr int kMinute = 60 * 30;
  Scenario scenario = scenario_with(rules_of(5, 1), kMinute);
  scenario.blows = {{100, {0, Misfortune::kDestroyed}}, {200, {1, Misfortune::kDestroyed}}};
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  EXPECT(result.server.back().board.limit_reached == znet::DedicatedLimit::kTime);
  EXPECT(lives.has_said("60 Seconds"));
  EXPECT(lives.messages.size() >= 2);
  lives.expect_right();
  EXPECT(result.lobby_line == "Round over. The time is up. It is a draw.");
  EXPECT(result.lobby_scores.size() == 2);
}

// With the rule off, the pilot only watches, and the score still counts.
TEST(dedicated_scoring_without_respawn) {
  if (!have_game()) return;
  znet::DedicatedRules rules = rules_of(5, 10);
  rules.has_respawn = false;
  Scenario scenario = scenario_with(rules, 900);
  scenario.blows = {{60, {0, Misfortune::kDestroyed}}};
  Lives lives;
  const Comparison result = play(scenario, &lives);
  if (result.server.empty()) return;
  constexpr int kWatchingCamera = 4;
  EXPECT(lives.own_returns == 0 && lives.camera_at_end == kWatchingCamera);
  EXPECT(result.server.back().mechs[0].respawns == 0);
  EXPECT(result.server.back().board.scores[0].suicides == 1);
  EXPECT(lives.wrong_score == 0);
}
