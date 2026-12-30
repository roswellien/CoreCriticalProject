#include "server/control_queue.h"

#include <algorithm>

namespace mw3server {

void ControlQueue::reset() {
  const bool is_crouched = current_.is_crouched;
  stop();
  current_ = znet::DedicatedControls{};
  current_.is_crouched = is_crouched;
  newest_ = 0;
  applied_ = 0;
}

void ControlQueue::add(uint32_t step, const znet::DedicatedControls& controls) {
  const int64_t number = step;
  if (number > newest_) {
    const bool is_off = number - position_ > kMaxStepsAhead || position_ - number > kMaxStepsBehind;
    if (!is_following_ || is_off) start_at(number);
    newest_ = number;
    steps_without_news_ = 0;
  }
  if (!is_following_) return;

  if (number > position_) {
    waiting_.emplace(number, controls);
  } else if (number > applied_) {
    // Too late for its own step, but newer than what the mech is doing.
    current_ = controls;
    applied_ = number;
  }
}

znet::DedicatedControls ControlQueue::take_step() {
  if (!is_following_) return current_;
  if (++steps_without_news_ > kMaxStepsWithoutNews) {
    stop();
    return current_;
  }

  ++position_;
  adjust_distance();
  while (!waiting_.empty() && waiting_.begin()->first <= position_) {
    applied_ = waiting_.begin()->first;
    current_ = waiting_.begin()->second;
    waiting_.erase(waiting_.begin());
  }
  return current_;
}

void ControlQueue::start_at(int64_t newest) {
  waiting_.clear();
  is_following_ = true;
  // A pilot's first steps can be fewer than the delay. Then this starts below
  // zero, and the mech waits those steps.
  position_ = newest - kStartDelaySteps;
  window_steps_ = 0;
}

void ControlQueue::stop() {
  // Nothing moves or fires any more, but the mech keeps its posture. For an
  // absolute torso, a twist of zero would be the way back to the middle.
  znet::DedicatedControls at_rest;
  at_rest.is_crouched = current_.is_crouched;
  // The pilot is only silent. The presses must not be counted from zero again.
  at_rest.presses = current_.presses;
  at_rest.fire_mode = current_.fire_mode;
  at_rest.selected_weapons = current_.selected_weapons;
  at_rest.current_weapon = current_.current_weapon;
  current_ = at_rest;
  waiting_.clear();
  is_following_ = false;
  steps_without_news_ = 0;
}

// Once a window, one step more or less. The queue can be too full, because the
// first controls came late or the pilot's clock runs fast; then it would delay
// everything for good. Or the pilot's game stood still and lost some steps, or
// its clock runs slow; then its controls would always come too late, and the
// world would count steps that the pilot has not made yet.
void ControlQueue::adjust_distance() {
  const int64_t ahead = newest_ - position_;
  const bool is_new_window = window_steps_ == 0;
  least_ahead_ = is_new_window ? ahead : std::min(least_ahead_, ahead);
  most_ahead_ = is_new_window ? ahead : std::max(most_ahead_, ahead);
  if (++window_steps_ < kDistanceWindowSteps) return;
  window_steps_ = 0;
  if (least_ahead_ > kStartDelaySteps) {
    ++position_;
  } else if (most_ahead_ < 1) {
    --position_;  // the present controls count for one world step more
  }
}

}  // namespace mw3server
