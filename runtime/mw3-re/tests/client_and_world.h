#pragma once
// A real client in a dedicated round's arena, and the server's world taking the
// same steps beside it. What the network does is left out, but for its delay.
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "check.h"
#include "crt/msvc_rand.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/dedicated_mech_choice.h"
#include "round_program.h"
#include "scripted_pilot.h"
#include "stepped_world.h"

using znet::DedicatedControls;
using znet::DedicatedMechState;
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;
using znet::DedicatedWorldState;

constexpr uint32_t kOwnId = 2;
constexpr uint32_t kOtherId = 3;

using IsHeld = std::function<bool(int step, int command)>;

struct Drive {
  std::vector<DedicatedControls> controls;   // one per step
  std::vector<DedicatedMechState> own_mech;  // after that step
  std::vector<znet::DedicatedCockpitState> cockpit;
};

struct Press {
  int step;
  int command;
};
struct Blow {
  int step;  // just before it
  SteppedWorldOrder::Blow blow;
};

// One of the game's own mechs, with changes that a pilot could make in the MechLab.
struct MechOfPilot : mech3::DedicatedMechChoice {
  MechOfPilot() = default;
  explicit MechOfPilot(const DedicatedMechChoice& stock) : DedicatedMechChoice(stock) {}
  std::function<void(znet::DedicatedLoadout*)> change;

  // Only while a game is open, which knows its own mechs.
  znet::DedicatedLoadout loadout() const {
    const auto stock = mech3::stock_loadout(roster, variant);
    EXPECT(stock.has_value());
    znet::DedicatedLoadout result = stock.value_or(znet::DedicatedLoadout{});
    if (change) change(&result);
    return result;
  }
};
struct MechsOfPilots {
  MechOfPilot own;
  MechOfPilot other;
};

struct Scenario {
  IsHeld is_held;
  std::vector<Press> presses;
  std::vector<Blow> blows;
  int steps = 2400;
  // Without answers the client is all by itself. With them, each one is this many
  // steps old when it gets there.
  bool has_answers = false;
  int delay = 0;
  std::function<bool(int step)> is_lost;  // the answer to this step never gets there
  // SteppedWorldStart's
  uint32_t map_key = kC1mp1;
  std::optional<uint8_t> start_point;
  float duel_distance = 0;
  MechsOfPilots mechs;
  // Without rules, a destroyed mech stays destroyed and nothing is counted.
  std::optional<znet::DedicatedRules> rules;
  // Each side has its own chance, as in a real round. A seed for the client, and the next
  // one for the server.
  uint32_t random_seed = 1;
  // Fills in the second pilot's controls for a step, given the state before it.
  std::function<void(int step, const DedicatedWorldState& state, SteppedWorldOrder* order)> second;
  // In the client after each step, with the server's state after the same step.
  std::function<void(int step, const ScriptedPilot& pilot, const DedicatedWorldState& state)> look;
};

struct Comparison {
  Drive drive;
  std::vector<DedicatedWorldState> server;  // after the same steps
  std::vector<float> server_jet_fuel;  // of the first mech, after the same steps
  std::vector<znet::DedicatedCrater> craters;
  // Back in the lobby: its line about the round, and its score table.
  std::string lobby_line;
  std::vector<std::string> lobby_scores;
};

// While it exists, the game begins its random numbers with this and not with the time.
class FixedRandomSeed {
 public:
  explicit FixedRandomSeed(uint32_t seed) { crt::rand_fixed_seed() = seed; }
  ~FixedRandomSeed() { crt::rand_fixed_seed() = last_; }
  FixedRandomSeed(const FixedRandomSeed&) = delete;
  FixedRandomSeed& operator=(const FixedRandomSeed&) = delete;

 private:
  std::optional<uint32_t> last_ = crt::rand_fixed_seed();
};

// A client that drives, and the server's world that gets the same controls.
inline Comparison compare(const Scenario& scenario) {
  Comparison result;
  forget_player_mech();  // of the tests before this one
  SteppedWorldStart start;
  start.game_dir = MW3_GAME_DIR;
  start.pilot_ids = {kOwnId, kOtherId};
  start.map_key = scenario.map_key;
  start.start_point = scenario.start_point;
  start.duel_distance = scenario.duel_distance;
  start.has_rules = scenario.rules.has_value();
  start.rules = scenario.rules.value_or(znet::DedicatedRules{});
  start.random_seed = scenario.random_seed + 1;
  const FixedRandomSeed fixed_seed(scenario.random_seed);
  RoundProgram game("dedicated_compare_client");
  start.mechs = {scenario.mechs.own.loadout(), scenario.mechs.other.loadout()};
  SteppedWorld world;
  DedicatedWorldState at_start;
  const bool has_world = world.start(start, &at_start);
  EXPECT(has_world);
  if (!has_world) return result;

  FakeRoundServer& server = game.server;
  server.place_mechs = {start.mechs[0], start.mechs[1]};
  server.rules = start.rules;
  server.rules.has_respawn = start.has_rules && start.rules.has_respawn;
  int step = 0;
  size_t next_blow = 0;
  std::vector<SteppedWorldAnswer> answers;
  game.max_passes = 20000;
  ScriptedPilot pilot([&](int command) { return scenario.is_held(step, command); });
  server.on_controls = [&] {
    // Called before each step, so this is where the last one ended.
    DedicatedMechState now;
    EXPECT(pilot.read_mech(&now));
    if (step > 0) {
      result.drive.own_mech.push_back(now);
      result.drive.cockpit.push_back(pilot.read_cockpit());
      if (scenario.look) scenario.look(step, pilot, result.server.back());
    }
    ++step;
  };
  server.after_controls = [&] {
    SteppedWorldOrder order;
    order.controls[0] = server.controls_sent.back();
    const auto& blows = scenario.blows;
    for (; next_blow < blows.size() && blows[next_blow].step <= step; ++next_blow) {
      order.blows.push_back(blows[next_blow].blow);
    }
    if (scenario.second) {
      scenario.second(step, answers.empty() ? at_start : answers.back().state, &order);
    }
    SteppedWorldAnswer answer;
    EXPECT(world.step(order, &answer));
    answer.state.mechs[0].controls_step = static_cast<uint32_t>(step);
    answers.push_back(answer);
    result.server.push_back(answer.state);
    result.server_jet_fuel.push_back(answer.jet_fuel[0]);
    result.craters.insert(result.craters.end(), answer.new_craters.begin(),
                          answer.new_craters.end());
    // The client takes this in after the present step.
    const int answered_step = step - scenario.delay;
    if (!scenario.has_answers || answered_step < 1) return;
    const SteppedWorldAnswer& arriving = answers[static_cast<size_t>(answered_step - 1)];
    if (!scenario.is_lost || !scenario.is_lost(answered_step)) {
      server.next_world_state = arriving.state;
    }
    // These are sent again until they get there.
    server.next_craters.insert(server.next_craters.end(), arriving.new_craters.begin(),
                               arriving.new_craters.end());
  };
  game.then_join_from_the_main_menu();
  game.then("lobby", [&] { return game.lobby() != nullptr; },
            [&] { server.begin(1, scenario.map_key); });
  game.then(
      "loaded", [&] { return server.answers.size() == 1; },
      [&] {
        server.status.phase = DedicatedRoundPhase::kActive;
        server.next_world_state = at_start;
      });
  for (const Press& press : scenario.presses) {
    game.then(
        "press", [&step, press] { return step >= press.step; },
        [&pilot, press] { pilot.press(press.command); });
  }
  game.then(
      "driven", [&] { return step > scenario.steps; },
      [&] {
        const DedicatedWorldState& last = result.server.back();
        // The places with a pilot are the first ones here, as in the message.
        for (size_t i = 0; i < last.mechs.size(); ++i) {
          server.status.final_scores[i] = {last.mechs[i].pilot_id, last.board.scores[i]};
        }
        const znet::DedicatedLimit limit = last.board.limit_reached;
        if (limit == znet::DedicatedLimit::kNone) return server.end(DedicatedRoundEnd::kOperator);
        const bool is_time_up = limit == znet::DedicatedLimit::kTime;
        server.end(is_time_up ? DedicatedRoundEnd::kTimeLimit : DedicatedRoundEnd::kKillLimit);
      });
  game.then(
      "back", [&] { return game.lobby_line().rfind("Round ", 0) == 0; },
      [&] {
        result.lobby_line = game.lobby_line();
        result.lobby_scores = game.lobby()->shown_scores;
      });
  game.run();
  result.drive.controls = server.controls_sent;
  EXPECT(result.drive.own_mech.size() >= static_cast<size_t>(scenario.steps));
  // The last step's end was not seen in the client.
  result.drive.controls.resize(result.drive.own_mech.size());
  result.server.resize(result.drive.own_mech.size());
  return result;
}
