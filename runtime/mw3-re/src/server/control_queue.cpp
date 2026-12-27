#include "server/control_queue.h"

#include <algorithm>

namespace mw3server {

void ControlQueue::reset() {
  stop();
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
  skip_a_step_if_too_far_behind();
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
  // Nothing moves any more, but the mech keeps its posture.
  znet::DedicatedControls at_rest;
  at_rest.is_crouched = current_.is_crouched;
  at_rest.torso_is_absolute = current_.torso_is_absolute;
  current_ = at_rest;
  waiting_.clear();
  is_following_ = false;
  steps_without_news_ = 0;
}

// The first controls may have come late, or the pilot's clock may run fast.
// Then the queue would delay everything after them for good.
void ControlQueue::skip_a_step_if_too_far_behind() {
  const int64_t ahead = newest_ - position_;
  least_ahead_ = window_steps_ == 0 ? ahead : std::min(least_ahead_, ahead);
  if (++window_steps_ < kTrimWindowSteps) return;
  window_steps_ = 0;
  if (least_ahead_ > kStartDelaySteps) ++position_;
}

}  // namespace mw3server
