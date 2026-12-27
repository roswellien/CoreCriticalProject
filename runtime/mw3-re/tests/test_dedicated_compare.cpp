// The client's own mech against the server's: a real client drives in the arena,
// then the server's world gets exactly the controls that the client sent. The
// client may only need corrections for lost messages and for what the other
// pilot does, so without those the two mechs must stay together.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>
#include <vector>

#include "check.h"
#include "round_program.h"
#include "scripted_pilot.h"
#include "server/round_world.h"

namespace {
using znet::DedicatedControls;
using znet::DedicatedMechState;
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;
using znet::DedicatedWorldState;

constexpr uint32_t kOwnId = 2;
constexpr uint32_t kOtherId = 3;

mw3server::WorldResult load_world(mw3server::RoundWorld* world, const char* scratch) {
  mw3server::RoundWorldConfig config;
  config.game_dir = MW3_GAME_DIR;
  config.scratch_dir = temp_dir(scratch);
  config.pilot_ids = {kOwnId, kOtherId};
  const mw3server::WorldResult result = world->load(config);
  if (result != mw3server::WorldResult::kOk) std::printf("  %s\n", world->last_error().c_str());
  return result;
}

// 80 seconds with everything a pilot can do so far.
bool is_held_at(int step, int command) {
  using namespace pilot_command;
  const auto within = [step](int from, int to) { return step >= from && step < to; };
  switch (command) {
    case kThrottleUp:
      return within(30, 90) || within(900, 980) || within(1500, 1530);
    case kThrottleDown:
      return within(420, 520) || within(1300, 1340);
    case kTurnLeft:
      return within(120, 200) || within(460, 560) || within(1600, 1900);
    case kTurnRight:
      return within(260, 300) || within(1000, 1100);
    case kTwistLeft:
      return within(330, 360) || within(1120, 1200);
    case kTwistRight:
      return within(620, 700);
    case kPitchUp:
      return within(640, 660);
    case kFire:
      return within(100, 160);
    default:
      return false;
  }
}
constexpr int kDriveSteps = 2400;

// A long way at speed over rough ground, with turns that the seed decides. It
// runs into slopes, rocks and walls.
bool is_held_on_rough_ground(uint32_t seed, int step, int command) {
  using namespace pilot_command;
  constexpr int kStepsPerTurn = 45;
  // A few well mixed bits for each stretch of the way (a linear congruential step).
  uint32_t mixed = (seed * 7919u + static_cast<uint32_t>(step / kStepsPerTurn)) * 2654435761u;
  mixed ^= mixed >> 15;
  if (command == kThrottleDown) return mixed % 11 == 0;
  if (command == kThrottleUp) return mixed % 11 != 0;
  if (command == kTurnLeft) return mixed % 5 == 1;
  if (command == kTurnRight) return mixed % 5 == 2;
  return false;
}

using IsHeld = std::function<bool(int step, int command)>;

struct Drive {
  std::vector<DedicatedControls> controls;   // one per step
  std::vector<DedicatedMechState> own_mech;  // after that step
};

Drive drive_client(const DedicatedWorldState& at_start, const IsHeld& is_held, bool presses_keys) {
  Drive drive;
  RoundProgram game("dedicated_compare_client");
  FakeRoundServer& server = game.server;
  int step = 0;
  game.max_passes = 20000;
  ScriptedPilot pilot([&](int command) { return is_held(step, command); });
  server.on_controls = [&] {
    // Called before each step, so this is where the last one ended.
    DedicatedMechState now;
    EXPECT(pilot.read_mech(&now));
    if (step > 0) drive.own_mech.push_back(now);
    ++step;
  };
  game.then_join_from_the_main_menu();
  game.then("lobby", [&] { return game.lobby() != nullptr; }, [&] { server.begin(1); });
  game.then(
      "loaded", [&] { return server.answers.size() == 1; },
      [&] {
        server.status.phase = DedicatedRoundPhase::kActive;
        server.next_world_state = at_start;
      });
  const std::pair<int, int> presses[] = {{600, pilot_command::kCrouch},
                                         {720, pilot_command::kCrouch},
                                         {780, pilot_command::kCentreTorso},
                                         {1250, pilot_command::kCentreTorso},
                                         {1400, pilot_command::kPower}};
  for (const auto& [at, command] : presses) {
    if (!presses_keys) break;
    const int wanted_step = at;
    const int wanted_command = command;
    game.then(
        "press", [&step, wanted_step] { return step >= wanted_step; },
        [&pilot, wanted_command] { pilot.press(wanted_command); });
  }
  game.then(
      "driven", [&] { return step > kDriveSteps; },
      [&] { server.end(DedicatedRoundEnd::kOperator); });
  game.then("back", game.lobby_says("Round ended by the server."), [] {});
  game.run();
  drive.controls = server.controls_sent;
  drive.controls.resize(drive.own_mech.size());
  return drive;
}
void compare_drives(const IsHeld& is_held, bool presses_keys) {
  forget_player_mech();  // of the tests before this one
  DedicatedWorldState at_start;
  {
    mw3server::RoundWorld world;
    EXPECT(load_world(&world, "dedicated_compare_start") == mw3server::WorldResult::kOk);
    if (!world.is_loaded()) return;
    at_start = world.state();
    at_start.step = 1;
  }
  const Drive drive = drive_client(at_start, is_held, presses_keys);
  EXPECT(drive.controls.size() >= kDriveSteps);

  mw3server::RoundWorld world;
  EXPECT(load_world(&world, "dedicated_compare_server") == mw3server::WorldResult::kOk);
  if (!world.is_loaded()) return;
  float largest_distance = 0, largest_yaw = 0, largest_torso = 0, way = 0;
  std::array<float, 3> last = at_start.mechs[0].position;
  const char* csv_path = std::getenv("MW3_COMPARE_CSV");
  FILE* csv = csv_path ? std::fopen(csv_path, "w") : nullptr;
  for (size_t i = 0; i < drive.controls.size(); ++i) {
    world.step({drive.controls[i], DedicatedControls{}});
    const DedicatedMechState server = world.state().mechs[0];
    const DedicatedMechState& client = drive.own_mech[i];
    const float distance =
        std::hypot(server.position[0] - client.position[0], server.position[1] - client.position[1],
                   server.position[2] - client.position[2]);
    const auto yaw = [](const DedicatedMechState& s) {
      return 2 * std::atan2(s.facing_y, s.facing_w);
    };
    largest_distance = std::max(largest_distance, distance);
    largest_yaw =
        std::max(largest_yaw, std::abs(std::remainder(yaw(server) - yaw(client), 6.2831853f)));
    largest_torso = std::max(largest_torso, std::abs(server.torso_yaw - client.torso_yaw) +
                                                std::abs(server.torso_pitch - client.torso_pitch));
    way += std::hypot(server.position[0] - last[0], server.position[2] - last[2]);
    last = server.position;
    if (csv) {
      std::fprintf(csv, "%zu,%d,%d,%d,%d,%d", i + 1, drive.controls[i].throttle,
                   drive.controls[i].turn, drive.controls[i].twist, drive.controls[i].is_crouched,
                   static_cast<int>(drive.controls[i].centring));
      for (const DedicatedMechState* s : {&client, &server})
        std::fprintf(csv, ",%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d,%d", s->position[0],
                     s->position[1], s->position[2], yaw(*s), s->torso_yaw, s->torso_pitch,
                     s->throttle, s->turn, s->motion, s->is_crouched);
      std::fprintf(csv, "\n");
    }
  }
  if (csv) std::fclose(csv);
  std::printf("  %zu steps over %.0f m: at most %.4f m, %.5f rad and %.5f rad of the torso apart\n",
              drive.controls.size(), way, largest_distance, largest_yaw, largest_torso);
  EXPECT(way > 200.0f);
  EXPECT(largest_distance < 0.01f);
  EXPECT(largest_yaw < 0.001f);
  EXPECT(largest_torso < 0.001f);
}
}  // namespace

TEST(dedicated_compare_all_controls) {
  if (!have_game()) return;
  compare_drives(is_held_at, true);
}

TEST(dedicated_compare_rough_ground) {
  if (!have_game()) return;
  const char* seed_text = std::getenv("MW3_COMPARE_SEED");
  // Other seeds may differ here where the mech walks into something that breaks:
  // its pieces and the gulls on it move at random, on each side by themselves.
  constexpr uint32_t kSeedWithoutBreakage = 2;
  const uint32_t seed =
      seed_text != nullptr ? static_cast<uint32_t>(std::atoi(seed_text)) : kSeedWithoutBreakage;
  compare_drives(
      [seed](int step, int command) { return is_held_on_rough_ground(seed, step, command); },
      false);
}
