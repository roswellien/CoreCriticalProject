#include "mech3/fixed_step.h"

#include <algorithm>

#include "gamez/zutil/zfix.h"

namespace mech3 {

namespace {
bool g_enabled = true;
}  // namespace

// #1164: this rounding decides which drawn frame a step runs on, and so which
// frame's input it samples. Counting the time more exactly (whole nanoseconds,
// integer units) moves steps to other frames, which changes gameplay.
int FixedStep::feed(double frame_seconds) {
  const double counted = std::clamp(frame_seconds, 0.0, kMaxFrameSeconds);
  pending_seconds_ += counted;
  int steps = 0;
  // A tiny allowance, so 30 frames of exactly 1/30 s each run 30 steps even
  // when the sum lands a rounding error below a whole step.
  const double whole_step = kStepSeconds - 1e-9;
  while (pending_seconds_ >= whole_step) {
    pending_seconds_ = std::max(0.0, pending_seconds_ - kStepSeconds);
    ++steps;
  }
  return steps;
}

float FixedStep::alpha() const {
  return static_cast<float>(std::clamp(pending_seconds_ / kStepSeconds, 0.0, 1.0));
}

void FixedStep::reset() { pending_seconds_ = 0; }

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
