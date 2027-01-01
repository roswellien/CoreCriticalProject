// A real client in a dedicated round's arena, against a scripted server: how its
// mech gets there, what it sends, how it follows the server's states, and every
// way out.
#include <cmath>

#include "check.h"
#include "mech3/app_view.h"
#include "mech3/dedicated_return_file.h"
#include "mech3/fixed_step.h"
#include "mech3/message_panel.h"
#include "mech_misfortunes.h"
#include "round_program.h"
#include "scripted_pilot.h"
#include "upgrades/settings/upgrades.h"

namespace {
using znet::DedicatedMechState;
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;
using znet::DedicatedWorldState;

constexpr uint32_t kOwnId = 2;
constexpr uint32_t kOtherId = 3;
constexpr const char* kIdleLine = "Waiting for the server to start a round.";
// Two places on c1mp1's level ground, some way apart.
const std::array<float, 3> kOwnPlace = {-3176.66f, -36.07f, -1209.66f};
const std::array<float, 3> kOtherPlace = {-3176.66f, -36.07f, -1259.66f};

DedicatedMechState standing_at(uint32_t pilot_id, const std::array<float, 3>& position) {
  DedicatedMechState state;
  state.pilot_id = pilot_id;
  state.position = position;
  state.motion = 1;
  make_whole(&state);
  return state;
}

DedicatedWorldState first_state() {
  DedicatedWorldState world;
  world.step = 1;
  world.mechs = {standing_at(kOwnId, kOwnPlace), standing_at(kOtherId, kOtherPlace)};
  return world;
}

float distance(const std::array<float, 3>& a, const std::array<float, 3>& b) {
  return std::hypot(a[0] - b[0], a[2] - b[2]);
}

// What the arena's message panel says now, its lines joined again.
std::string arena_messages() {
  std::string text;
  mech3::MessagePanel* panel = mech3::message_panel();
  if (panel == nullptr) return text;
  for (size_t i = 0; i < panel->lines.size(); ++i) {
    const char* line = panel->lines[i].text;
    if (line[0] == '\0') continue;
    if (!text.empty()) text += ' ';
    text += line;
  }
  return text;
}

struct DriveGame {
  RoundProgram program;
  FakeRoundServer& server = program.server;
  size_t rounds = 0;
  bool is_walking = false;
  ScriptedPilot pilot;

  explicit DriveGame(const char* write_dir, platform::Render3D* renderer = nullptr,
                     platform::Input* input = nullptr)
      : program(write_dir, renderer, input),
        pilot([this](int command) { return is_walking && command == pilot_command::kThrottleUp; }) {
    forget_player_mech();
    program.then_join_from_the_main_menu();
    program.then("lobby", program.lobby_says(kIdleLine), [this] { server.begin(1); });
  }

  // The round begins at the server, which sends this state.
  void then_enter_the_arena(const DedicatedWorldState& state = first_state()) {
    const size_t answers = ++rounds;
    program.then("loaded", program.briefing_says("Loaded. Waiting for the server."),
                 [this, state, answers] {
                   program.expect_held(answers);
                   server.status.phase = DedicatedRoundPhase::kActive;
                   server.next_world_state = state;
                 });
    program.then("in the arena", [this] { return is_in_arena(); }, [] {});
  }
  bool is_in_arena() const { return program.app->current() == &mech3::states().core; }
  std::function<bool()> has_sent(size_t steps) {
    return [this, steps] { return server.controls_sent.size() >= steps; };
  }
  DedicatedMechState own_mech() const {
    DedicatedMechState state;
    EXPECT(pilot.read_mech(&state));
    return state;
  }
};
}  // namespace

TEST(dedicated_drive_starts_where_the_server_says_and_ends_with_the_round) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_start");
  FakeRoundServer& server = game.server;
  mech3::set_fixed_step_enabled(false);  // --variable-step, which a server cannot follow
  upgrades::set_bits(~0u);
  const uint32_t all_upgrades = upgrades::bits();
  upgrades::set_bits(0);
  for (uint64_t round = 1; round <= 2; ++round) {
    game.then_enter_the_arena();
    const size_t steps = 60 * round;
    game.program.then("driven", game.has_sent(steps), [&, round] {
      EXPECT(distance(game.own_mech().position, kOwnPlace) < 0.05f);
      DedicatedMechState other;
      EXPECT(game.pilot.read_other_mech(kOtherId, &other));
      EXPECT(distance(other.position, kOtherPlace) < 0.05f);
      // Nothing of the original player-to-player game.
      EXPECT(server.game_messages_sent == 0 && !mech3::program_net_running());
      EXPECT(mech3::fixed_step_enabled() && upgrades::bits() == all_upgrades);
      EXPECT(game.program.engine->loads == static_cast<int>(round));
      server.end(DedicatedRoundEnd::kOperator);
    });
    game.program.then("back", game.program.lobby_says("Round ended by the server."), [&, round] {
      EXPECT(game.program.engine->cleanups == static_cast<int>(round));
      EXPECT(mech3::missions().done == 0 && znet::is_dedicated_session());
      EXPECT(!mech3::fixed_step_enabled());
      DedicatedMechState other;
      EXPECT(!game.pilot.read_other_mech(kOtherId, &other));
      if (round == 1) server.begin(2);
    });
  }
  game.program.run();
  mech3::set_fixed_step_enabled(true);
  EXPECT(game.program.boxes.empty());
}

TEST(dedicated_drive_follows_the_servers_states) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_states");
  FakeRoundServer& server = game.server;
  const auto send_state = [&](float own_x_off, float other_x_off) {
    DedicatedWorldState state = first_state();
    state.step = static_cast<uint32_t>(server.controls_sent.size()) + 2;
    state.mechs[0].controls_step = static_cast<uint32_t>(server.controls_sent.size());
    state.mechs[0].position[0] += own_x_off;
    state.mechs[1].position[0] += other_x_off;
    server.next_world_state = state;
  };
  float own_x = 0;
  game.then_enter_the_arena();
  game.program.then("standing", game.has_sent(30), [&] {
    own_x = game.own_mech().position[0];
    send_state(1.0f, 0);
  });
  game.program.then("a little later", game.has_sent(33), [&] {
    const float moved = game.own_mech().position[0] - own_x;
    EXPECT(moved > 0.05f && moved < 0.6f);  // on its way, not there at once
  });
  game.program.then("smoothly there", game.has_sent(110), [&] {
    EXPECT(std::fabs(game.own_mech().position[0] - own_x - 1.0f) < 0.05f);
    send_state(21.0f, 0);
  });
  game.program.then("at once", game.has_sent(113), [&] {
    EXPECT(std::fabs(game.own_mech().position[0] - own_x - 21.0f) < 0.05f);
    send_state(21.0f, 8.0f);
  });
  game.program.then("the other moved", game.has_sent(173), [&] {
    DedicatedMechState other;
    EXPECT(game.pilot.read_other_mech(kOtherId, &other));
    EXPECT(std::fabs(other.position[0] - kOtherPlace[0] - 8.0f) < 0.5f);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// The other pilot's mech walks, and does not only slide from place to place.
TEST(dedicated_drive_shows_the_other_mech_walking) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_other_walks");
  FakeRoundServer& server = game.server;
  constexpr float kSpeed = 20.0f;  // metres a second, along x
  size_t steps_before_the_walk = 0;
  server.on_controls = [&] {
    if (steps_before_the_walk == 0) return;
    const size_t steps = server.controls_sent.size() - steps_before_the_walk;
    DedicatedWorldState state = first_state();
    state.step = static_cast<uint32_t>(server.controls_sent.size()) + 1;
    DedicatedMechState& other = state.mechs[1];
    other.position[0] += kSpeed * static_cast<float>(steps) / 30.0f;
    other.velocity[0] = kSpeed;
    other.facing_w = other.facing_y = -std::sqrt(0.5f);
    other.throttle = 0.9f;
    other.motion = 8;
    server.next_world_state = state;
  };
  game.then_enter_the_arena();
  game.program.then("standing", game.has_sent(30),
                    [&] { steps_before_the_walk = server.controls_sent.size(); });
  game.program.then("walking", game.has_sent(150), [&] {
    DedicatedMechState other;
    EXPECT(game.pilot.read_other_mech(kOtherId, &other));
    EXPECT(other.position[0] - kOtherPlace[0] > 60.0f);
    EXPECT(other.throttle > 0.6f);  // on its way to 0.9
    constexpr int kWalking = 7;     // Mech::anim_state from here on
    EXPECT(other.motion >= kWalking);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// A torso that the server has turned, after a restart of this game for example.
TEST(dedicated_drive_takes_the_servers_torso) {
  if (!have_game()) return;
  constexpr float kTorsoYaw = 1.0f, kTorsoPitch = 0.1f;
  DriveGame game("dedicated_drive_torso");
  FakeRoundServer& server = game.server;
  game.then_enter_the_arena();
  game.program.then("standing", game.has_sent(30), [&] {
    EXPECT(std::fabs(game.own_mech().torso_yaw) < 0.01f);
    DedicatedWorldState state = first_state();
    state.mechs[0].controls_step = static_cast<uint32_t>(server.controls_sent.size());
    state.mechs[0].torso_yaw = kTorsoYaw;
    state.mechs[0].torso_pitch = kTorsoPitch;
    server.next_world_state = state;
  });
  game.program.then("turned", game.has_sent(110), [&] {
    EXPECT(std::fabs(game.own_mech().torso_yaw - kTorsoYaw) < 0.01f);
    EXPECT(std::fabs(game.own_mech().torso_pitch - kTorsoPitch) < 0.01f);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// The connection seems to work, but the server no longer hears the pilot and has
// stopped the mech. Later both go on with the pilot's settings.
TEST(dedicated_drive_stops_when_the_server_does_not_follow) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_silent");
  FakeRoundServer& server = game.server;
  DedicatedMechState at_rest;
  int16_t cruising_throttle = 0;
  game.then_enter_the_arena();
  game.is_walking = true;
  game.program.then("walking", game.has_sent(150), [&] {
    EXPECT(game.own_mech().throttle > 0.1f);
    game.is_walking = false;  // no key is held, and the throttle stays
    game.pilot.choose_steady_throttle_and_torso_return();
  });
  game.program.then("cruising", game.has_sent(155), [&] {
    cruising_throttle = server.controls_sent.back().throttle;
    EXPECT(cruising_throttle > 0);
    server.is_following = false;
  });
  game.program.then("stopped", game.has_sent(450), [&] {
    at_rest = game.own_mech();
    EXPECT(!mech3::dedicated_round_is_reconnecting());
    EXPECT(std::fabs(at_rest.throttle) < 0.05f);
    EXPECT(server.controls_sent.back().throttle == cruising_throttle);
    EXPECT(server.controls_sent.back().torso_is_absolute);
    server.is_following = true;
  });
  game.program.then("walking again", game.has_sent(540), [&] {
    EXPECT(distance(game.own_mech().position, at_rest.position) > 1.0f);
    EXPECT(server.controls_sent.back().throttle == cruising_throttle);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// Keys that act once go to the server as counts, one press of a key per step, and
// act here in the same step.
TEST(dedicated_drive_sends_presses) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_presses");
  FakeRoundServer& server = game.server;
  const auto times_sent = [&server](znet::PilotCommand command) {
    return static_cast<int>(server.controls_sent.back().presses[static_cast<size_t>(command)]);
  };
  size_t steps_at_the_presses = 0;
  game.then_enter_the_arena();
  game.program.then("standing", game.has_sent(30), [&] {
    EXPECT(!game.own_mech().is_powered_down);
    steps_at_the_presses = server.controls_sent.size();
    for (int i = 0; i < 3; ++i) game.pilot.press(pilot_command::kPower);
    EXPECT(!game.own_mech().is_powered_down);  // not before the step
  });
  game.program.then("shut down", game.has_sent(60), [&] {
    using znet::PilotCommand;
    EXPECT(times_sent(PilotCommand::kTogglePower) == 3);
    EXPECT(times_sent(PilotCommand::kAlphaStrike) == 0);
    const auto power = static_cast<size_t>(PilotCommand::kTogglePower);
    for (size_t i = 0; i < 3; ++i) {
      EXPECT(server.controls_sent[steps_at_the_presses + i].presses[power] == i + 1);
    }
    EXPECT(game.own_mech().is_powered_down);
    EXPECT(server.game_messages_sent == 0);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

TEST(dedicated_drive_stops_while_the_connection_is_lost_and_goes_on) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_lost");
  FakeRoundServer& server = game.server;
  DedicatedMechState at_loss, at_rest;
  int passes = 0;
  game.then_enter_the_arena();
  game.is_walking = true;
  game.program.then("walking", game.has_sent(150), [&] {
    game.pilot.choose_steady_throttle_and_torso_return();
    at_loss = game.own_mech();
    server.lose_server();
  });
  // No controls are counted without a connection, so this counts drawn frames.
  game.program.then(
      "stopped", [&] { return ++passes > 600; },
      [&] {
        EXPECT(game.is_in_arena() && mech3::dedicated_round_is_reconnecting());
        at_rest = game.own_mech();
        EXPECT(std::fabs(at_rest.throttle) < 0.05f);
        EXPECT(distance(at_rest.position, at_loss.position) < 80.0f);
        server.controls_sent.clear();  // a new connection numbers them from 1
        server.take_back(1);
        server.on_answer = [&] { server.status.phase = DedicatedRoundPhase::kActive; };
      });
  game.program.then("walking again", game.has_sent(90), [&] {
    EXPECT(game.is_in_arena() && !mech3::dedicated_round_is_reconnecting());
    EXPECT(game.program.engine->loads == 1 && game.program.engine->cleanups == 0);
    EXPECT(distance(game.own_mech().position, at_rest.position) > 1.0f);
    EXPECT(server.controls_sent.back().torso_is_absolute);
    server.lose_server();
  });
  game.program.then(
      "lost again", [] { return mech3::dedicated_round_is_reconnecting(); },
      [&] { server.take_as_newcomer(5); });
  game.program.then("the round is over",
                    game.program.lobby_says("That round is over. Waiting for the next one."),
                    [&] { EXPECT(game.program.engine->cleanups == 1); });
  game.program.run();
  EXPECT(game.program.boxes.empty());
}

namespace {
constexpr int kDead = 10;  // Mech::anim_state

void destroy(DedicatedMechState* mech, uint8_t by) {
  mech->damage.armour.fill(0);
  mech->damage.structure.fill(0);
  mech->motion = kDead;
  mech->destroyed_by = by;
}
}  // namespace

// Without respawn, a pilot without a mech watches the round, and does so again after a
// lost connection.
TEST(dedicated_drive_a_destroyed_pilot_watches) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_destroyed");
  FakeRoundServer& server = game.server;
  server.rules.has_respawn = false;
  constexpr int kWatchingCamera = 4;
  const auto is_watching = [&] {
    return game.own_mech().motion == kDead &&
           mech3::program_view_camera_id() == kWatchingCamera;
  };
  DedicatedWorldState state = first_state();
  state.step = 100;
  destroy(&state.mechs[0], 1);
  game.then_enter_the_arena();
  game.program.then("alive", game.has_sent(40), [&] {
    EXPECT(game.pilot.count_kill_lines() == 0);
    EXPECT(game.own_mech().motion != kDead);
    server.next_world_state = state;
  });
  game.program.then("destroyed", game.has_sent(45), [&] {
    EXPECT(game.own_mech().motion == kDead);
    EXPECT(game.pilot.count_kill_lines() == 1);
  });
  game.program.then("watching", is_watching, [&] {
    ++state.step;
    server.next_world_state = state;
  });
  game.program.then("still watching", game.has_sent(500), [&] {
    EXPECT(is_watching() && game.pilot.count_kill_lines() == 1);
    EXPECT(!server.controls_sent.back().is_trigger_down);
    server.lose_server();
  });
  game.program.then(
      "lost", [] { return mech3::dedicated_round_is_reconnecting(); },
      [&] {
        server.controls_sent.clear();
        server.take_back(1);
        server.on_answer = [&] {
          server.status.phase = DedicatedRoundPhase::kActive;
          ++state.step;
          server.next_world_state = state;
        };
      });
  game.program.then("watching again", game.has_sent(60), [&] {
    EXPECT(is_watching() && game.pilot.count_kill_lines() == 1);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
  EXPECT(game.program.boxes.empty());
}

// The mech comes back on the server while this pilot's connection is lost.
TEST(dedicated_drive_comes_back_after_a_lost_connection) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_comes_back");
  FakeRoundServer& server = game.server;
  DedicatedWorldState state = first_state();
  const DedicatedWorldState at_start = state;
  state.step = 100;
  destroy(&state.mechs[0], 0);
  state.board.scores[0].suicides = 1;
  int camera = -1;
  game.then_enter_the_arena();
  game.program.then("alive", game.has_sent(40), [&] {
    camera = mech3::program_view_camera_id();
    server.next_world_state = state;
  });
  // Long enough for the original to ask for a new mech, which only the server gives.
  game.program.then("still a wreck", game.has_sent(500), [&] {
    EXPECT(game.own_mech().motion == kDead);
    EXPECT(mech3::current_pilot()->multiplayer()->deaths_of(2) == 1);
    server.lose_server();
  });
  constexpr float kMovedBy = 30.0f;
  game.program.then(
      "lost", [] { return mech3::dedicated_round_is_reconnecting(); },
      [&] {
        server.controls_sent.clear();
        server.take_back(1);
        server.on_answer = [&] {
          server.status.phase = DedicatedRoundPhase::kActive;
          const uint32_t step = state.step + 1;
          state.mechs = at_start.mechs;
          state.step = step;
          state.mechs[0].position[0] += kMovedBy;
          state.mechs[0].respawns = 1;
          server.next_world_state = state;
        };
      });
  game.program.then("back", game.has_sent(30), [&] {
    const DedicatedMechState own = game.own_mech();
    EXPECT(own.motion != kDead);
    EXPECT(std::fabs(own.position[0] - at_start.mechs[0].position[0] - kMovedBy) < 0.1f);
    EXPECT(mech3::program_view_camera_id() == camera);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("lobby", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
  EXPECT(game.program.boxes.empty());
}

// After a lost connection the first that a client hears of a death can be a moment before
// the new mech comes. The old one's limbs are still flying then, and its effects run.
TEST(dedicated_drive_comes_back_in_the_middle_of_a_death) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_early_return");
  FakeRoundServer& server = game.server;
  DedicatedWorldState state = first_state();
  const DedicatedWorldState at_start = state;
  game.then_enter_the_arena();
  constexpr int kLives = 4;
  size_t steps = 0;
  for (int life = 1; life <= kLives; ++life) {
    steps += 40;
    game.program.then("alive", game.has_sent(steps), [&] {
      EXPECT(game.own_mech().motion != kDead);
      state.step += 40;
      destroy(&state.mechs[0], 1);
      destroy(&state.mechs[1], 0);
      server.next_world_state = state;
    });
    steps += 3 * life;  // another moment of the death each time
    game.program.then("comes back", game.has_sent(steps), [&, life] {
      EXPECT(game.own_mech().motion == kDead);
      state.step += 3;
      state.mechs = at_start.mechs;
      state.mechs[0].respawns = state.mechs[1].respawns = static_cast<uint8_t>(life);
      server.next_world_state = state;
    });
  }
  // Long enough for the effects of all the deaths to end.
  game.program.then("in the arena for a while", game.has_sent(steps + 400), [&] {
    DedicatedMechState other;
    EXPECT(game.pilot.read_other_mech(kOtherId, &other) && other.motion != kDead);
    EXPECT(game.own_mech().motion != kDead);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("lobby", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
  EXPECT(game.program.boxes.empty());
}

// The one who takes over a place gets a line of their own, and the old one is gone.
TEST(dedicated_drive_scores_a_new_pilot) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_new_pilot");
  FakeRoundServer& server = game.server;
  DedicatedWorldState state = first_state();
  const uint32_t old_pilot = state.mechs[1].pilot_id;
  constexpr uint32_t kNewPilot = 77;
  state.board.scores[1].kills = 3;
  game.then_enter_the_arena(state);
  game.program.then("three kills", game.has_sent(10), [&] {
    EXPECT(mech3::current_pilot()->multiplayer()->kills_of(old_pilot) == 3);
    ++state.step;
    state.mechs[1].pilot_id = kNewPilot;
    state.board.scores[1] = {};
    server.next_world_state = state;
  });
  game.program.then("taken over", game.has_sent(20), [&] {
    mech3::MultiplayerGame* rules = mech3::current_pilot()->multiplayer();
    EXPECT(rules->kills_of(kNewPilot) == 0 && rules->kills_of(old_pilot) == -1);
    EXPECT(rules->lobby_players.size() == 2 && rules->score_lines.size() == 2);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("lobby", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// Pilots come and go while the round runs. Each one's mech is shown, and only as long as
// the server has it.
TEST(dedicated_drive_shows_everyone_who_is_there) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_everyone");
  FakeRoundServer& server = game.server;
  constexpr uint32_t kFirstId = 10;
  constexpr size_t kOwnPlaceNumber = 4, kPilots = 8;
  constexpr size_t kLeaving = 2, kNewPlace = 12;
  DedicatedWorldState state;
  state.step = 1;
  const auto position_of = [](size_t place) {
    std::array<float, 3> position = kOwnPlace;
    position[0] += 25.0f * (static_cast<float>(place) - static_cast<float>(kOwnPlaceNumber));
    return position;
  };
  const auto pilot_of = [](size_t place) {
    return place == kOwnPlaceNumber ? kOwnId : kFirstId + static_cast<uint32_t>(place);
  };
  const auto put_pilot = [&](size_t place) {
    state.mechs[place] = standing_at(pilot_of(place), position_of(place));
  };
  const auto send = [&] {
    ++state.step;
    state.mechs[kOwnPlaceNumber].controls_step =
        static_cast<uint32_t>(server.controls_sent.size());
    server.next_world_state = state;
  };
  const auto expect_shown = [&] {
    for (size_t place = 0; place < state.mechs.size(); ++place) {
      if (place == kOwnPlaceNumber) continue;
      DedicatedMechState other;
      const bool is_there = state.mechs[place].pilot_id != 0;
      EXPECT(game.pilot.read_other_mech(pilot_of(place), &other) == is_there);
      if (is_there) EXPECT(distance(other.position, position_of(place)) < 0.05f);
    }
  };
  for (size_t place = 0; place < kPilots; ++place) put_pilot(place);
  game.then_enter_the_arena(state);
  game.program.then("eight", game.has_sent(20), [&] {
    expect_shown();
    EXPECT(mech3::current_pilot()->multiplayer()->score_lines.size() == kPilots);
    // One pilot's missiles are locked onto the one who leaves in the next state.
    state.mechs[0].lock_place = kLeaving;
    for (uint8_t& shots : state.mechs[0].shots) ++shots;
    send();
  });
  game.program.then("one fires", game.has_sent(25), [&] {
    EXPECT(game.pilot.count_shots_locked_on(pilot_of(0), pilot_of(kLeaving)) > 0);
    state.mechs[0].lock_place = znet::kNoPlace;
    state.mechs[kLeaving] = {};
    send();
  });
  game.program.then("the target has left", game.has_sent(27), [&] {
    EXPECT(ScriptedPilot::count_shots() > 0);
    state.mechs[0] = {};  // the shooter, with its missiles still in the air
    send();
  });
  game.program.then("the shooter too", game.has_sent(30), [&] {
    EXPECT(ScriptedPilot::count_shots() == 0);
  });
  game.program.then("both have left", game.has_sent(40), [&] {
    expect_shown();
    put_pilot(kNewPlace);
    send();
  });
  game.program.then("one has come", game.has_sent(60), [&] {
    expect_shown();
    // One of the others destroys another one: one line, and nobody else's mech changes.
    destroy(&state.mechs[1], kNewPlace);
    send();
  });
  game.program.then("one is destroyed", game.has_sent(80), [&] {
    EXPECT(game.pilot.count_kill_lines() == 0);  // it counts from here on
    DedicatedMechState destroyed, destroyer;
    EXPECT(game.pilot.read_other_mech(pilot_of(1), &destroyed) && destroyed.motion == kDead);
    EXPECT(game.pilot.read_other_mech(pilot_of(kNewPlace), &destroyer));
    EXPECT(destroyer.motion != kDead && game.own_mech().motion != kDead);
    destroy(&state.mechs[3], kOwnPlaceNumber);
    send();
  });
  game.program.then("another one too", game.has_sent(100), [&] {
    EXPECT(game.pilot.count_kill_lines() == 1);
    // A server with a new pilot's place whose mech has not come yet.
    put_pilot(kLeaving);
    destroy(&state.mechs[kLeaving], znet::kByServer);
    send();
  });
  game.program.then("no mech yet", game.has_sent(120), [&] {
    DedicatedMechState other;
    EXPECT(!game.pilot.read_other_mech(pilot_of(kLeaving), &other));
    put_pilot(kLeaving);
    state.mechs[kLeaving].respawns = 1;
    send();
  });
  game.program.then("now it has", game.has_sent(140), [&] {
    DedicatedMechState other;
    EXPECT(game.pilot.read_other_mech(pilot_of(kLeaving), &other) && other.motion != kDead);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("lobby", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// Each place has the mech that the server says, and a new pilot brings another one. It
// comes when the server's does; until then the old pilot's wreck lies there.
TEST(dedicated_drive_shows_the_mech_that_each_pilot_has) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_each_mech");
  FakeRoundServer& server = game.server;
  constexpr int32_t kAnnihilator = 0, kBlackHawk = 2, kStrider = 14;
  constexpr uint32_t kNewPilot = 77;
  server.place_mechs = {mech3::stock_loadout(kBlackHawk, 0), mech3::stock_loadout(kStrider, 0)};
  server.gave_client_another_mech = true;
  server.has_told_mechs = false;
  DedicatedWorldState state = first_state();
  const auto send = [&] {
    ++state.step;
    server.next_world_state = state;
  };
  game.program.then("loaded", game.program.briefing_says("Loaded. Waiting for the server."), [&] {
    server.status.phase = DedicatedRoundPhase::kActive;
    server.next_world_state = state;
  });
  int passes = 0;
  constexpr int kPassesToWait = 20;
  game.program.then("not without its mech", [&] { return ++passes > kPassesToWait; }, [&] {
    EXPECT(!game.is_in_arena());
    server.has_told_mechs = true;
  });
  game.program.then("in the arena", game.has_sent(10), [&] {
    EXPECT(game.pilot.read_roster() == kBlackHawk);
    EXPECT(game.pilot.read_other_roster(kOtherId) == kStrider);
    const std::string told = "The server does not allow your mech.";
    EXPECT(arena_messages().find(told) != std::string::npos);
    destroy(&state.mechs[1], 0);
    send();
  });
  game.program.then("destroyed", game.has_sent(20), [&] {
    server.place_mechs[1] = mech3::stock_loadout(kAnnihilator, 0);
    server.place_mechs[1]->armour[0] = 1;  // one of the new pilot's own variants
    state.mechs[1].pilot_id = kNewPilot;
    send();
  });
  game.program.then("taken over", game.has_sent(30), [&] {
    EXPECT(game.pilot.read_other_roster(kNewPilot) == kStrider);
    const uint8_t respawns = static_cast<uint8_t>(state.mechs[1].respawns + 1);
    state.mechs[1] = standing_at(kNewPilot, kOtherPlace);
    state.mechs[1].respawns = respawns;
    server.has_told_mechs = false;
    send();
  });
  game.program.then("not told yet", game.has_sent(40), [&] {
    EXPECT(game.pilot.read_other_roster(kNewPilot) == kStrider);
    server.has_told_mechs = true;
    send();
  });
  game.program.then("the new mech", game.has_sent(50), [&] {
    EXPECT(game.pilot.read_other_roster(kNewPilot) == kAnnihilator);
    DedicatedMechState other;
    EXPECT(game.pilot.read_other_mech(kNewPilot, &other) && other.motion != kDead);
    EXPECT(distance(other.position, kOtherPlace) < 0.05f);
    // Its next life is the same mech.
    ++state.mechs[1].respawns;
    send();
  });
  game.program.then("again", game.has_sent(60), [&] {
    EXPECT(game.pilot.read_other_roster(kNewPilot) == kAnnihilator);
    destroy(&state.mechs[0], 1);
    send();
  });
  game.program.then("destroyed too", game.has_sent(70), [&] {
    state.mechs[0] = standing_at(kOwnId, kOwnPlace);
    state.mechs[0].respawns = 1;
    send();
  });
  game.program.then("own mech again", game.has_sent(80), [&] {
    EXPECT(game.pilot.read_roster() == kBlackHawk && game.own_mech().motion != kDead);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("lobby", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// The server says step 0 while it hears nothing from this pilot. That does not make
// the fall an old one, from which the mech would get up at once.
TEST(dedicated_drive_lies_as_long_as_there) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_fall");
  constexpr int kFallenOnItsFront = 13;  // Mech::anim_state
  constexpr uint8_t kFallsForward = 1;   // Mech::action_objects
  constexpr uint8_t kGetsUpFromFront = 5;
  DedicatedWorldState state = first_state();
  state.step = 100;
  state.mechs[0].controls_step = 0;
  state.mechs[0].action = kFallsForward;
  game.then_enter_the_arena();
  game.program.then("standing", game.has_sent(300), [&] { game.server.next_world_state = state; });
  const auto lies = [&] { return game.own_mech().motion == kFallenOnItsFront; };
  size_t steps_when_down = 0;
  game.program.then("down", lies, [&] {
    steps_when_down = game.server.controls_sent.size();
    ++state.step;
    state.mechs[0].action = 0;
    state.mechs[0].motion = kFallenOnItsFront;
    game.server.next_world_state = state;
  });
  game.program.then(
      "still down",
      [&] { return game.server.controls_sent.size() >= steps_when_down + 100; },
      [&] {
        EXPECT(lies() && game.own_mech().action != kGetsUpFromFront);
        game.server.end(DedicatedRoundEnd::kOperator);
      });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

// It was destroyed before this pilot came, which is no news.
TEST(dedicated_drive_finds_a_wreck) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_wreck");
  DedicatedWorldState state = first_state();
  destroy(&state.mechs[1], 0);
  game.then_enter_the_arena(state);
  game.program.then("first", game.has_sent(1),
                    [&] { EXPECT(game.pilot.count_kill_lines() == 0); });
  game.program.then("in the arena for a while", game.has_sent(60), [&] {
    DedicatedMechState other;
    EXPECT(game.pilot.read_other_mech(kOtherId, &other) && other.motion == kDead);
    EXPECT(game.own_mech().motion != kDead);
    EXPECT(game.pilot.count_kill_lines() == 0);
    game.server.end(DedicatedRoundEnd::kOperator);
  });
  game.program.then("back", game.program.lobby_says("Round ended by the server."), [] {});
  game.program.run();
}

TEST(dedicated_drive_server_gone_for_good) {
  if (!have_game()) return;
  DriveGame game("dedicated_drive_gone");
  game.then_enter_the_arena();
  game.program.then("driving", game.has_sent(30), [&] {
    game.server.can_return = false;
    game.server.lose_server();
  });
  game.program.then(
      "told", [&] { return !game.program.boxes.empty(); },
      [&] {
        EXPECT(game.program.boxes[0] == "Connection to the dedicated server was lost.");
        EXPECT(game.program.engine->cleanups == 1);
      });
  game.program.run();
}

// Escape and Y in the arena.
TEST(dedicated_drive_leaves_from_the_arena) {
  if (!have_game()) return;
  for (const bool is_connected : {true, false}) {
    upgrades::set_bits(0);
    ScriptedKeyboard keyboard;
    DriveGame game("dedicated_drive_leaves", nullptr, &keyboard);
    constexpr uint32_t kEscape = 0x01, kY = 0x15;
    game.then_enter_the_arena();
    game.program.then("driving", game.has_sent(30), [&] {
      if (!is_connected) game.server.lose_server();
    });
    game.program.then(
        "asks", [&] { return is_connected || mech3::dedicated_round_is_reconnecting(); },
        [&] { keyboard.key(kEscape, true); });
    int passes = 0;
    game.program.then(
        "answers", [&] { return ++passes > 30; },
        [&] {
          EXPECT(game.is_in_arena());
          keyboard.key(kEscape, false);
          keyboard.key(kY, true);
        });
    const auto at_main = [&] {
      return game.program.app->current() == &mech3::states().main && !znet::session().open;
    };
    game.program.then("left", at_main, [&] {
      EXPECT(!mech3::dedicated_round_is_held() && game.program.engine->cleanups == 1);
      EXPECT(upgrades::bits() == 0);  // the pilot's own again
      EXPECT(mech3::load_dedicated_return_key("test") == znet::DedicatedReturnKey{});
    });
    game.program.run();
    EXPECT(game.program.boxes.empty());
  }
}

TEST(dedicated_drive_lost_views_return_to_the_lobby) {
  if (!have_game()) return;
  RefusingRenderer renderer;
  DriveGame game("dedicated_drive_lost_views", &renderer);
  game.then_enter_the_arena();
  game.program.then("driving", game.has_sent(30), [&] { renderer.has_lost_views = true; });
  const char* const out_of_memory = "This game ran out of video memory.";
  game.program.then("views lost", game.program.lobby_says(out_of_memory), [&] {
    EXPECT(znet::is_dedicated_session() && game.program.engine->cleanups == 1);
    EXPECT(!game.program.engine->mission_targets_unusable());
  });
  game.program.run();
  EXPECT(game.program.boxes.empty());
}
