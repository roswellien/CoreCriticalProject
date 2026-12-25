#include "mech3/fixed_step.h"

#include <algorithm>
#include <cmath>

#include "gamez/zutil/zfix.h"

namespace mech3 {

namespace {
bool g_enabled = true;
}  // namespace

// The frame's time is capped at kMaxFrameSeconds (ztimer's max_dt) before it
// is owed: a stall runs at most 4 steps, then the game slows down instead of
// piling up steps. Both clocks had this cap; it is kept as it was.
int FixedStep::feed_units(uint64_t units) {
  owed_units_ += std::min<uint64_t>(units, kMaxFrameNs * 30u);
  const uint64_t steps = owed_units_ / kStepUnits;
  owed_units_ -= steps * kStepUnits;
  return static_cast<int>(steps);
}

int FixedStep::feed_ns(uint64_t frame_ns) { return feed_units(frame_ns * 30u); }

// Seconds (a scaled or capped ztimer dt, the tests): turned into whole units
// with the part of a unit left over carried to the next frame, so 144 frames
// of 1/144 s are exactly 30 steps. The tiny allowance keeps a sum that lands a
// rounding error below a whole unit from dropping it.
int FixedStep::feed(double frame_seconds) {
  const double counted = std::clamp(frame_seconds, 0.0, kMaxFrameSeconds);
  const double exact = counted * 3e10 + fraction_units_;
  const double whole = std::floor(exact + 1e-3);
  fraction_units_ = exact - whole;
  return feed_units(static_cast<uint64_t>(whole));
}

float FixedStep::alpha() const {
  return static_cast<float>(static_cast<double>(owed_units_) / static_cast<double>(kStepUnits));
}

void FixedStep::reset() {
  owed_units_ = 0;
  fraction_units_ = 0;
}

bool fixed_step_enabled() { return g_enabled; }
void set_fixed_step_enabled(bool on) {
  g_enabled = on;
  zfix::core_critical_fixed_step() = on;  // ours (#766): keeps upstream's fixed clock off while this runs
}

FixedStep& mission_fixed_step() {
  static FixedStep step;
  return step;
}

std::function<void()>& after_each_step() {
  static std::function<void()> hook;
  return hook;
}

}  // namespace mech3
