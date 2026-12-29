#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "physics_shots_pair.h"

// #1155: every weapon scenario run by the original's tick, by the on-demand
// driver, and by the driver checking each sample it skips. The first two also
// run in processes of their own (mw3physics_pair).

namespace {

using physics_shots::Halt;
using physics_shots_pair::Admission;
using physics_shots_pair::Fault;
using physics_shots_pair::Outcome;
using physics_shots_pair::Role;

struct Line {
  std::string text;
  bool is_work = false;
};

struct Run {
  std::vector<Line> lines;
  Outcome outcome;
};

Run run(const std::string& scenario, Role role, Admission admission, Fault fault = Fault::kNone) {
  Run result;
  const auto record = [&result](uint32_t observation, const char* phase, const char* object,
                                const char* field, uint32_t bits) {
    char text[160];
    std::snprintf(text, sizeof text, "%u %s %s %s %08x", observation, phase, object, field, bits);
    result.lines.push_back({text, std::string(phase) == "work"});
  };
  result.outcome = physics_shots_pair::run_scenario(scenario, role, admission, record, fault);
  return result;
}

// The first gameplay line that differs, or empty.
std::string first_difference(const Run& expected, const Run& actual) {
  const size_t count = std::max(expected.lines.size(), actual.lines.size());
  for (size_t i = 0; i < count; ++i) {
    const std::string left = i < expected.lines.size() ? expected.lines[i].text : "(nothing)";
    const std::string right = i < actual.lines.size() ? actual.lines[i].text : "(nothing)";
    if (left == right) continue;
    if (i < expected.lines.size() && expected.lines[i].is_work) return "";
    return "line " + std::to_string(i) + ": '" + left + "' and '" + right + "'";
  }
  return "";
}

bool is_halted(const Outcome& outcome) {
  return outcome.halt != Halt::kNone || outcome.scheduler_halt != physics_scheduler::Halt::kNone;
}

void expect_same_as_original(Role role) {
  for (const std::string& scenario : physics_shots_pair::scenario_names()) {
    const Run original = run(scenario, Role::kReference, Admission::kOneByOne);
    EXPECT(!original.lines.empty());
    for (const Admission admission :
         {Admission::kAllAtOnce, Admission::kOneByOne, Admission::kIrregular}) {
      const Run candidate = run(scenario, role, admission);
      const std::string difference = first_difference(original, candidate);
      if (!difference.empty() || is_halted(candidate.outcome))
        std::printf("  %s: halt %d, scheduler halt %d, %s\n", scenario.c_str(),
                    static_cast<int>(candidate.outcome.halt),
                    static_cast<int>(candidate.outcome.scheduler_halt), difference.c_str());
      EXPECT(difference.empty());
      EXPECT(!is_halted(candidate.outcome));
    }
  }
}

}  // namespace

TEST(physics_shots_match_the_original_tick) { expect_same_as_original(Role::kCandidate); }

TEST(physics_shots_skip_nothing_that_matters) { expect_same_as_original(Role::kAuditedCandidate); }

// Every way the rest of the world could mislead the driver shows, as a halt or
// as a different result.
TEST(physics_shots_catch_unreported_changes) {
  struct Case {
    Fault fault;
    const char* scenario;
    Halt halt;  // kNone: only the comparison can tell
  };
  const Case cases[] = {
      {Fault::kTargetMovesUnreported, "long_missiles", Halt::kNone},
      {Fault::kDrawUnreported, "drift", Halt::kUnannouncedDraw},
      {Fault::kSpawnUnreported, "straight", Halt::kUnknownShot},
      {Fault::kSpawnUnreported, "slots", Halt::kUnknownShot},
      {Fault::kMoveUnreported, "obstacles", Halt::kNone},
      {Fault::kMoveUnreported, "same_sample", Halt::kNone},
      {Fault::kZoneChangeUnreported, "obstacles", Halt::kNone},
      {Fault::kRadarReadUnreported, "shot_down", Halt::kNone},
      {Fault::kShotDownUnreported, "shot_down", Halt::kNone},
      {Fault::kWaterLeftOut, "water", Halt::kNone},
      {Fault::kHiddenLeftOut, "hidden_shooter", Halt::kNone},
      {Fault::kOneSampleTooFar, "obstacles", Halt::kNone},
  };
  for (const Case& wrong : cases) {
    const Run original = run(wrong.scenario, Role::kReference, Admission::kOneByOne);
    const Run candidate = run(wrong.scenario, Role::kCandidate, Admission::kOneByOne, wrong.fault);
    const bool is_caught =
        candidate.outcome.halt == wrong.halt &&
        (wrong.halt != Halt::kNone || !first_difference(original, candidate).empty());
    if (!is_caught)
      std::printf("  fault %d in %s: halt %d\n", static_cast<int>(wrong.fault), wrong.scenario,
                  static_cast<int>(candidate.outcome.halt));
    EXPECT(is_caught);
  }
}

// The audit is what would show a movement bound that lets a shot sleep through
// something, so it must notice the wrong clear spaces.
TEST(physics_shots_audit_finds_a_wake_that_comes_too_late) {
  const auto audit = [](const char* scenario, Fault fault) {
    return run(scenario, Role::kAuditedCandidate, Admission::kAllAtOnce, fault).outcome.halt;
  };
  EXPECT(audit("water", Fault::kWaterLeftOut) == Halt::kMissedEvent);
  EXPECT(audit("hidden_shooter", Fault::kHiddenLeftOut) == Halt::kMissedEvent);
  EXPECT(audit("obstacles", Fault::kOneSampleTooFar) == Halt::kMissedEvent);
}

// A flag no shipped weapon uses stops the run by the weapon's name.
TEST(physics_shots_refuse_weapons_that_do_not_ship) {
  const auto halt_of = [](const std::function<void(zwep::WeaponDef&)>& change) {
    const auto ignore = [](uint32_t, const char*, const char*, const char*, uint32_t) {};
    physics_firing_range::FiringRange range(Role::kCandidate, Fault::kNone, ignore, 4);
    change(range.weapon(physics_firing_range::kNarc));
    range.at(1, 2, [&range] { range.fire(physics_firing_range::kNarc, {0, 50, 0}, {1, 0, 0}); });
    range.run({3});
    const zwep::WeaponDef* named = range.driver()->unsupported_weapon();
    EXPECT((named != nullptr) == (range.driver()->halt() == Halt::kUnsupportedWeapon));
    return range.driver()->halt();
  };
  EXPECT(halt_of([](zwep::WeaponDef&) {}) == Halt::kNone);
  for (const uint32_t flag :
       {zwep::kBounces, zwep::kInstant, zwep::kMine, zwep::kLockOnLead, zwep::kMultiTarget,
        zwep::kRemoteDetonate, zwep::kTetherGuided, zwep::kHitOwner})
    EXPECT(halt_of([flag](zwep::WeaponDef& def) { def.flags |= flag; }) ==
           Halt::kUnsupportedWeapon);
  EXPECT(halt_of([](zwep::WeaponDef& def) { def.gravity = 9; }) == Halt::kUnsupportedWeapon);
  EXPECT(halt_of([](zwep::WeaponDef& def) { def.detonation_distance_sq = 25; }) ==
         Halt::kUnsupportedWeapon);
  EXPECT(halt_of([](zwep::WeaponDef&) { zwep::hit_state().dt = 0.02f; }) == Halt::kStepChanged);
}

// Every shot killed by what a shot hit, in the middle of the tick, is not covered.
TEST(physics_shots_refuse_to_kill_all_inside_a_tick) {
  const auto ignore = [](uint32_t, const char*, const char*, const char*, uint32_t) {};
  physics_firing_range::FiringRange range(Role::kCandidate, Fault::kNone, ignore, 4);
  physics_firing_range::Panel& wall = range.add_wall(20);
  wall.takes_damage = true;
  wall.when_hit = [&range] { range.kill_all(); };
  range.at(1, 2, [&range] { range.fire(physics_firing_range::kAc10, {0, 50, 0}, {1, 0, 0}); });
  range.run({5});
  EXPECT(range.driver()->halt() == Halt::kWrongTime);
}

// Skipped time costs nothing; a missile costs its own arithmetic at most.
TEST(physics_shots_work_follows_events_not_time) {
  const auto candidate = [](const std::string& scenario) {
    return run(scenario, Role::kCandidate, Admission::kAllAtOnce).outcome;
  };
  for (const char* span : {"30", "300", "3000"}) {
    const Outcome idle = candidate(std::string("work_idle_") + span);
    EXPECT(idle.work.visits == 0);
    EXPECT(idle.queue.queue_inserts == 1);  // the observation at the end

    const Outcome straight = candidate(std::string("work_straight_") + span);
    EXPECT(straight.work.visits == 0);
    EXPECT(straight.segment_queries == 0);
    EXPECT(straight.work.skipped_steps == 1);
    EXPECT(straight.work.jump_rounds < 100);
    // The shooting, the shot's wake at its range, and the observation.
    EXPECT(straight.queue.queue_inserts == 3);
  }
  for (const std::string missile :
       {"work_lrm", "work_srm", "work_streak", "work_narc", "work_big_lrm", "work_tag_missile"}) {
    const Outcome original = run(missile, Role::kReference, Admission::kOneByOne).outcome;
    const Outcome demanded = candidate(missile);
    const uint32_t samples_worked_out = demanded.work.skipped_steps + demanded.work.shot_updates;
    // The original checks for collisions once in every sample but the last,
    // where the missile reaches its range first.
    EXPECT(samples_worked_out == original.segment_queries + 1);
    // Others can hit LRM_BG, so it is in the world in every sample.
    const uint32_t most_updates = missile == "work_big_lrm" ? samples_worked_out : 20;
    EXPECT(demanded.work.shot_updates <= most_updates);
    EXPECT(demanded.segment_queries <= most_updates);
    std::printf("  %s: %u samples, %u collision checks for the original's %u\n", missile.c_str(),
                samples_worked_out, demanded.segment_queries, original.segment_queries);
  }
}
