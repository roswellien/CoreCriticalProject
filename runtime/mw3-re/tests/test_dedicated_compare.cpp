// The client's own mech against the server's: a real client drives in the arena,
// and the server's world gets exactly the controls that the client sends. The
// client may only need corrections for lost messages and for what the other
// pilot does, so without those the two mechs must stay together. With them, it must
// come back to where the server has it.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "check.h"
#include "client_and_world.h"

namespace {
using znet::DedicatedMechState;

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

float yaw_of(const DedicatedMechState& state) {
  return 2 * std::atan2(state.facing_y, state.facing_w);
}

float distance_between(const DedicatedMechState& a, const DedicatedMechState& b) {
  return std::hypot(a.position[0] - b.position[0], a.position[1] - b.position[1],
                    a.position[2] - b.position[2]);
}

// For looking at a difference: both mechs in each step, if MW3_COMPARE_CSV is set.
void write_csv(const Comparison& result) {
  const Drive& drive = result.drive;
  const char* path = std::getenv("MW3_COMPARE_CSV");
  FILE* csv = path != nullptr ? std::fopen(path, "w") : nullptr;
  if (csv == nullptr) return;
  std::fprintf(csv,
               "step,apart,c_motion,s_motion,c_action,s_action,c_limp,s_limp,c_off,s_off,c_heat,"
               "s_heat,c_speed,s_speed,c_throttle,s_throttle,wanted,c_x,c_y,c_z,s_x,s_y,s_z\n");
  for (size_t i = 0; i < result.server.size(); ++i) {
    const DedicatedMechState& c = drive.own_mech[i];
    const DedicatedMechState& s = result.server[i].mechs[0];
    std::fprintf(csv, "%zu,%.4f,%d,%d,%d,%d,%d,%d,%d,%d,%.4f,%.4f,%.3f,%.3f,%.4f,%.4f,%d", i + 1,
                 distance_between(c, s), c.motion, s.motion, c.action, s.action, c.limping_leg,
                 s.limping_leg, c.is_powered_down, s.is_powered_down, drive.cockpit[i].heat,
                 result.server[i].cockpits[0].heat, c.top_speed, s.top_speed, c.throttle,
                 s.throttle, drive.controls[i].throttle);
    for (const DedicatedMechState* mech : {&c, &s}) {
      for (float value : mech->position) std::fprintf(csv, ",%.4f", value);
    }
    std::fprintf(csv, "\n");
  }
  std::fclose(csv);
}

void compare_drives(const IsHeld& is_held, const std::vector<Press>& presses) {
  Scenario scenario;
  scenario.is_held = is_held;
  scenario.presses = presses;
  const Comparison result = compare(scenario);
  write_csv(result);
  if (result.server.empty()) return;
  float largest_distance = 0, largest_yaw = 0, largest_torso = 0, way = 0;
  std::array<float, 3> last = result.server[0].mechs[0].position;
  for (size_t i = 0; i < result.server.size(); ++i) {
    const DedicatedMechState& server = result.server[i].mechs[0];
    const DedicatedMechState& client = result.drive.own_mech[i];
    largest_distance = std::max(largest_distance, distance_between(server, client));
    const float yaw_apart = std::remainder(yaw_of(server) - yaw_of(client), 6.2831853f);
    largest_yaw = std::max(largest_yaw, std::abs(yaw_apart));
    largest_torso = std::max(largest_torso, std::abs(server.torso_yaw - client.torso_yaw) +
                                                std::abs(server.torso_pitch - client.torso_pitch));
    way += std::hypot(server.position[0] - last[0], server.position[2] - last[2]);
    last = server.position;
  }
  std::printf("  %zu steps over %.0f m: at most %.4f m, %.5f rad and %.5f rad of the torso apart\n",
              result.server.size(), way, largest_distance, largest_yaw, largest_torso);
  EXPECT(way > 200.0f);
  EXPECT(largest_distance < 0.01f);
  EXPECT(largest_yaw < 0.001f);
  EXPECT(largest_torso < 0.001f);
}

// Everything that a fight does to a mech, while its pilot drives and fires.
Scenario misfortunes(int delay) {
  using namespace pilot_command;
  Scenario scenario;
  scenario.is_held = [](int step, int command) {
    const auto within = [step](int from, int to) { return step >= from && step < to; };
    if (command == kThrottleUp) return within(30, 2400);
    if (command == kTurnLeft) return within(200, 260) || within(620, 680) || within(1700, 1790);
    if (command == kTurnRight) return within(330, 420) || within(1250, 1330);
    if (command == kFire) return within(120, 420) && step % 10 < 5;
    return false;
  };
  scenario.blows = {{250, {0, Misfortune::kLegHit}},       {400, {0, Misfortune::kLimp}},
                    {700, {0, Misfortune::kFallForward}},  {1150, {0, Misfortune::kEngineHit}},
                    {1400, {0, Misfortune::kFallBackward}}, {1900, {0, Misfortune::kOverheat}},
                    {2250, {0, Misfortune::kLoseLeftArm}}};
  scenario.has_answers = true;
  scenario.delay = delay;
  return scenario;
}

bool is_down(const DedicatedMechState& mech) {
  constexpr int kFalling = 11, kFallenBack = 12, kFallenFront = 13;  // Mech::anim_state
  return mech.action != 0 || mech.motion == kFalling || mech.motion == kFallenBack ||
         mech.motion == kFallenFront;
}

void compare_misfortunes(int delay) {
  const Scenario scenario = misfortunes(delay);
  const std::vector<Blow>& blows = scenario.blows;
  const Comparison result = compare(scenario);
  write_csv(result);
  if (result.server.empty()) return;
  float largest_upright = 0, largest_down = 0, way = 0;
  size_t worst_step = 0;
  int steps_down = 0, steps_off = 0;
  float largest_settled = 0;  // long enough after a blow, a fall or a shutdown
  int steps_since_change = 0;
  for (size_t i = 0; i < result.server.size(); ++i) {
    const DedicatedMechState& server = result.server[i].mechs[0];
    const DedicatedMechState& client = result.drive.own_mech[i];
    const float apart = distance_between(server, client);
    if (i > 0) way += distance_between(server, result.server[i - 1].mechs[0]);
    const bool is_blow = std::any_of(blows.begin(), blows.end(), [i](const Blow& blow) {
      return blow.step == static_cast<int>(i + 1);
    });
    const bool is_off = server.is_powered_down;
    if (is_off) ++steps_off;
    ++steps_since_change;
    if (is_blow || is_off || is_down(server) || is_down(client)) steps_since_change = 0;
    constexpr int kStepsToSettle = 90;
    if (steps_since_change > kStepsToSettle) largest_settled = std::max(largest_settled, apart);
    if (is_down(server) || is_down(client)) {
      ++steps_down;
      largest_down = std::max(largest_down, apart);
    } else if (apart > largest_upright) {
      largest_upright = apart;
      worst_step = i + 1;
    }
  }
  EXPECT(largest_settled < (delay == 0 ? 0.05f : 0.3f));
  const size_t last = result.server.size() - 1;
  EXPECT(result.server[last].mechs[0].damage.structure == result.drive.own_mech[last].damage.structure);
  EXPECT(result.drive.own_mech[last].limping_leg == 0);
  EXPECT(steps_off > 30);
  std::printf("  delay %d, %.0f m: at most %.3f m apart upright (step %zu), %.3f m in %d steps down, "
              "%.3f m settled\n",
              delay, way, largest_upright, worst_step, largest_down, steps_down,
              largest_settled);
}
}  // namespace

TEST(dedicated_compare_all_controls) {
  if (!have_game()) return;
  using namespace pilot_command;
  compare_drives(is_held_at, {{600, kCrouch},
                              {720, kCrouch},
                              {780, kCentreTorso},
                              {1250, kCentreTorso},
                              {1400, kPower},
                              {1460, kPower}});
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
      {});
}

TEST(dedicated_compare_misfortunes_answered_at_once) {
  if (!have_game()) return;
  compare_misfortunes(0);
}

TEST(dedicated_compare_misfortunes_answered_late) {
  if (!have_game()) return;
  compare_misfortunes(6);
}
