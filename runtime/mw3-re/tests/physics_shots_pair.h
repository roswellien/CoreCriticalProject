#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "physics_firing_range.h"

// The weapon scenarios of the paired physics test (tests/physics_pair.cpp and
// tests/test_physics_shots.cpp): each fires shipped weapons on the test range.
namespace physics_shots_pair {

using physics_firing_range::Fault;
using physics_firing_range::Record;
using physics_firing_range::Role;

// How a scenario's samples are let through.
enum class Admission { kAllAtOnce, kOneByOne, kIrregular };

struct Outcome {
  bool is_known = false;  // the scenario exists
  physics_shots::Halt halt = physics_shots::Halt::kNone;
  physics_scheduler::Halt scheduler_halt = physics_scheduler::Halt::kNone;
  std::string unsupported_weapon;
  uint32_t samples = 0;
  uint32_t segment_queries = 0;
  physics_shots::WorkCounts work;
  physics_scheduler::WorkCounts queue;
};

const std::vector<std::string>& scenario_names();

Outcome run_scenario(const std::string& name, Role role, Admission admission, const Record& record,
                     Fault fault = Fault::kNone);

// The name with "_one", "_split" or "_uneven" (the admission) and "_v1", as the
// paired runner asks for it. False when it is not one of these.
bool run_paired(const std::string& scenario, bool is_candidate, const Record& record);

}  // namespace physics_shots_pair
