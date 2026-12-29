#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace mw3server {

// Decides which of a pilot's steps go on to the world. The two pilots share the
// way there, so one that sends the same steps again and again, or far more than
// a game makes, must not crowd out the other.
class ControlLimiter {
 public:
  // More than a game's 30, to let one catch up after its messages were held up.
  static constexpr double kStepsPerSecond = 60.0;
  static constexpr double kLargestBurst = 15.0;

  // Another pilot or another connection: the step numbers begin again. What was
  // used up stays used up, so reconnecting gains nothing.
  void reset() { newest_step_ = 0; }

  // How many of a message's steps go on, counted from its newest one: those that
  // are newer than all before, or none if the pilot is over its limit.
  size_t count_to_pass_on(uint32_t newest_step, size_t count, double now_seconds) {
    if (newest_step <= newest_step_) return 0;
    const size_t new_steps = std::min<size_t>(count, newest_step - newest_step_);
    const double earned = (now_seconds - counted_at_seconds_) * kStepsPerSecond;
    steps_left_ = std::min(kLargestBurst, steps_left_ + std::max(0.0, earned));
    counted_at_seconds_ = now_seconds;
    if (steps_left_ < static_cast<double>(new_steps)) return 0;
    steps_left_ -= static_cast<double>(new_steps);
    newest_step_ = newest_step;
    return new_steps;
  }

 private:
  uint32_t newest_step_ = 0;
  double steps_left_ = kLargestBurst;
  double counted_at_seconds_ = 0.0;
};

}  // namespace mw3server
