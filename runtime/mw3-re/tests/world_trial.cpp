// Measures how long the dedicated server's world needs for a step with many mechs that
// all walk and fire. Not a test: run it on a quiet computer that is to host rounds.
//   mw3world_trial <game directory> <scratch directory> <map> <mechs> <seconds>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "mech3/mech.h"
#include "mech3/mech_parts.h"
#include "mech3/weapon.h"
#include "server/round_rules.h"
#include "server/round_world.h"

// After the game's headers, which use names that windows.h defines as macros.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h, which it needs.
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

namespace mech3 {
void node_world_cached(void* node, float out[3]);
}

namespace {

using Clock = std::chrono::steady_clock;
using Position = std::array<float, 3>;

double memory_in_mb() {
  constexpr double kBytesPerMb = 1024.0 * 1024.0;
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS counters = {};
  ::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters));
  return static_cast<double>(counters.PeakWorkingSetSize) / kBytesPerMb;
#else
  rusage usage = {};
  ::getrusage(RUSAGE_SELF, &usage);
  return static_cast<double>(usage.ru_maxrss) * 1024.0 / kBytesPerMb;  // in kB there
#endif
}

Position torso_of(const mech3::Mech& mech) {
  Position at = {};
  mech3::node_world_cached(mech.torso->node, at.data());
  return at;
}

float distance_between(const Position& a, const Position& b) {
  return std::hypot(a[0] - b[0], a[2] - b[2]);
}

// Walks towards the nearest mech and fires everything at it.
znet::DedicatedControls fight(const znet::DedicatedWorldState& state,
                              const std::vector<mw3server::SpawnedPilot>& pilots, size_t place,
                              int step) {
  znet::DedicatedControls controls;
  const Position own_position = torso_of(*pilots[place].mech);
  float nearest = 1.0e9f;
  for (size_t i = 0; i < pilots.size(); ++i) {
    const bool is_opponent = i != place && state.mechs[i].pilot_id != 0 &&
                             state.mechs[i].destroyed_by == znet::kNoPlace;
    if (!is_opponent) continue;
    const Position position = torso_of(*pilots[i].mech);
    const float distance = distance_between(own_position, position);
    if (distance >= nearest) continue;
    nearest = distance;
    controls.target_place = static_cast<uint8_t>(i);
    controls.aim = position;
  }
  if (controls.target_place == znet::kNoPlace) return controls;

  const znet::DedicatedMechState& own = state.mechs[place];
  const float yaw = 2.0f * std::atan2(own.facing_y, own.facing_w);
  const float wanted_yaw =
      std::atan2(own_position[0] - controls.aim[0], own_position[2] - controls.aim[2]);
  const float off_course = std::remainder(wanted_yaw - yaw, 2.0f * 3.14159265f);
  // Around the opponent when it is near, so that nobody stands still.
  const float course = nearest < 120.0f ? off_course + 1.2f : off_course;
  controls.turn = znet::DedicatedControls::axis_from(std::clamp(course * 2.0f, -1.0f, 1.0f));
  controls.throttle = znet::DedicatedControls::kFull;
  controls.has_aim = true;
  controls.has_lock = true;
  controls.fire_mode = znet::FireMode::kGroup;
  const auto& weapons = *static_cast<const mech3::WeaponManager*>(pilots[place].mech->ammo);
  controls.selected_weapons = static_cast<uint16_t>((1u << weapons.count) - 1);
  controls.current_weapon = 0;
  controls.is_trigger_down = (step + static_cast<int>(place)) % 10 < 5;
  return controls;
}

double percentile(const std::vector<double>& sorted, double part) {
  return sorted[static_cast<size_t>(part * static_cast<double>(sorted.size() - 1))];
}

int run_trial(const char* game_dir, const char* scratch_dir, const char* map, int mechs,
              int seconds) {
  mw3server::RoundWorldConfig config;
  config.map = mech3::find_dedicated_map(map);
  if (config.map == nullptr) return 2;
  config.game_dir = std::filesystem::u8path(game_dir);
  config.scratch_dir = std::filesystem::u8path(scratch_dir);
  for (int i = 0; i < mechs; ++i) {
    config.pilot_ids.push_back(static_cast<uint32_t>(i) + 1);
    // Every mech another chassis. The game's list has none with the number 7.
    config.stock_mechs[static_cast<size_t>(i)].roster = i < 7 ? i : i + 1;
  }
  mw3server::RoundWorld world;
  const Clock::time_point load_start = Clock::now();
  if (world.load(config) != mw3server::WorldResult::kOk) {
    std::printf("trial: cannot load: %s\n", world.last_error().c_str());
    return 1;
  }
  const double load_seconds = std::chrono::duration<double>(Clock::now() - load_start).count();

  znet::DedicatedRules game_rules;
  game_rules.kill_limit = znet::kDedicatedNoLimit;
  game_rules.minutes = znet::kDedicatedNoLimit;
  mw3server::RoundRules rules(game_rules);
  std::vector<double> step_ms;
  double nearest_sum = 0;
  int shots = 0;
  const int steps = seconds * static_cast<int>(znet::kDedicatedStepsPerSecond);
  znet::DedicatedWorldState state = world.state();
  for (int step = 0; step < steps; ++step) {
    std::array<znet::DedicatedControls, znet::kDedicatedPlaces> controls;
    for (size_t place = 0; place < static_cast<size_t>(mechs); ++place) {
      if (state.mechs[place].destroyed_by != znet::kNoPlace) continue;
      controls[place] = fight(state, world.pilots(), place, step);
      nearest_sum += distance_between(controls[place].aim, torso_of(*world.pilots()[place].mech));
      // So that all of them fire all the time: the most work that a round can make.
      world.pilots()[place].mech->heat = 0;
      static_cast<mech3::WeaponManager*>(world.pilots()[place].mech->ammo)->set_unlimited(true);
    }
    const std::array<znet::DedicatedMechState, znet::kDedicatedPlaces> before = state.mechs;

    const Clock::time_point start = Clock::now();
    world.step(controls);
    state = world.state();
    std::array<mw3server::RoundRules::MechFate, znet::kDedicatedPlaces> fates;
    for (size_t i = 0; i < fates.size(); ++i) {
      fates[i] = {state.mechs[i].destroyed_by, world.is_wreck_at_rest(i)};
    }
    rules.finish_step(fates);
    for (size_t i = 0; i < fates.size(); ++i) {
      if (!rules.may_respawn(i)) continue;
      if (!world.respawn(i)) return 1;
      rules.note_respawn(i);
    }
    step_ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());

    for (size_t i = 0; i < before.size(); ++i) {
      for (size_t slot = 0; slot < before[i].shots.size(); ++slot) {
        shots += static_cast<uint8_t>(state.mechs[i].shots[slot] - before[i].shots[slot]);
      }
    }
  }

  int kills = 0;
  for (const znet::DedicatedScore& score : rules.board().scores) {
    kills += score.kills + score.suicides;
  }
  double sum = 0;
  for (double ms : step_ms) sum += ms;
  std::sort(step_ms.begin(), step_ms.end());
  std::printf(
      "trial: %s %d mechs, %d s: step mean %.2f ms, half %.2f, 99%% %.2f, 99.9%% %.2f, most %.2f; "
      "%.0f MB; %d shots, %d mechs destroyed, %zu craters, %.0f m to the nearest; loaded in "
      "%.1f s\n",
      map, mechs, seconds, sum / steps, percentile(step_ms, 0.5), percentile(step_ms, 0.99),
      percentile(step_ms, 0.999), step_ms.back(), memory_in_mb(), shots, kills,
      world.craters().size(), nearest_sum / (steps * mechs), load_seconds);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 6) {
    std::printf("mw3world_trial <game directory> <scratch directory> <map> <mechs> <seconds>\n");
    return 2;
  }
  const int mechs = std::atoi(argv[4]);
  const int seconds = std::atoi(argv[5]);
  const bool is_possible =
      mechs >= 1 && mechs <= static_cast<int>(znet::kDedicatedPlaces) && seconds >= 1;
  return is_possible ? run_trial(argv[1], argv[2], argv[3], mechs, seconds) : 2;
}
