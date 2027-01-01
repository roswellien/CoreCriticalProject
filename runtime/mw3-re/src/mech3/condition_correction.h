#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "gamez/znetwork/dedicated_motion.h"

// Ours (#1151): keeps the heat, ammunition and switches of a pilot's own mech where
// a dedicated server has them. Like the place (pose_correction.h), they change here
// at once, and the server's answer for a step is compared with what they were then.
namespace mech3 {

struct MechCondition {
  znet::DedicatedCockpitState cockpit;
  float top_speed = 0;
  bool is_powered_down = false;
  bool has_masc_on = false;
  bool has_ams_on = false;
};

class ConditionCorrection {
 public:
  // The steps' numbers start again: a new round, or a restored connection.
  void restart();

  // What the mech has after a step. Steps are numbered without gaps.
  void remember(uint32_t step, const MechCondition& condition);

  // What the mech should have now, given what it has now and what the server had
  // after `step`. Just `now` when that step is not known here (any more, or yet).
  MechCondition correct(uint32_t step, const MechCondition& server, const MechCondition& now);

 private:
  struct Entry {
    uint32_t step = 0;
    MechCondition condition;
  };
  static constexpr size_t kRememberedSteps = 128;  // 4 seconds

  std::array<Entry, kRememberedSteps> history_ = {};  // at step % size
};

}  // namespace mech3
