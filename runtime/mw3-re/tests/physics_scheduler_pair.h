#pragma once
#include <cstdint>
#include <functional>
#include <string>

// The scheduler scenarios of the paired physics test (tests/physics_pair.cpp),
// each run in a child process of its own by tests/physics_pair.cmake.
namespace physics_scheduler_pair {

// One traced value. Observations count from 0 and never go back.
using Record = std::function<void(uint32_t observation, const char* phase, const char* object,
                                  const char* field, uint32_t bits)>;

// Runs the named scenario; false when it is not one of these. The candidate
// runs work through the scheduler, the reference sweeps the action lists every
// sample as the game does.
bool run_scenario(const std::string& scenario, bool is_candidate, const Record& record);

}  // namespace physics_scheduler_pair
