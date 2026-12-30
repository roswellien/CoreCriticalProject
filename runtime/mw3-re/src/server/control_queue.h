#pragma once

#include <cstdint>
#include <map>

#include "gamez/znetwork/dedicated_motion.h"

namespace mw3server {

// One pilot's numbered controls on their way into the world. The world takes
// exactly one entry per step of its own, so sending more of them, or faster,
// moves no mech faster.
//
// The queue follows the pilot's step numbers a little behind the newest one, so
// that most late or repeated messages still arrive in time. A step whose
// controls are missing uses the last ones. They are usually the same, and the
// numbers go on, so a lost message normally makes no difference between this
// world and the pilot's own.
class ControlQueue {
 public:
  // How far the world stays behind the newest controls when they start.
  static constexpr int64_t kStartDelaySteps = 2;
  // With nothing new for this long, the mech stops.
  static constexpr int kMaxStepsWithoutNews = znet::kDedicatedMaxStepsWithoutNews;
  // Farther ahead or behind than this, the numbers start again at the newest.
  static constexpr int64_t kMaxStepsAhead = 10;
  static constexpr int64_t kMaxStepsBehind = 5;
  // How long the queue watches its distance before it changes it by one step.
  static constexpr int kDistanceWindowSteps = 30;

  // Another pilot, or the same one on a new connection: its numbers start again.
  // The mech stops.
  void reset();

  // Takes one numbered step (from 1). Old and repeated ones are ignored. Of
  // several that arrive together, the newest must come first.
  void add(uint32_t step, const znet::DedicatedControls& controls);

  // The controls for the world's next step.
  znet::DedicatedControls take_step();

  // The pilot's step that the last take_step() stood for; 0 if it had none.
  uint32_t current_step() const { return is_following_ ? static_cast<uint32_t>(position_) : 0; }

  // Whether the pilot's controls are coming in at present. The server notices a lost
  // connection only many seconds later.
  bool is_hearing_pilot() const { return is_following_; }

 private:
  void start_at(int64_t newest);
  void stop();
  void adjust_distance();

  std::map<int64_t, znet::DedicatedControls> waiting_;  // all after position_
  znet::DedicatedControls current_;
  bool is_following_ = false;
  int64_t position_ = 0;  // signed: may start just before the pilot's first step
  int64_t newest_ = 0;
  int64_t applied_ = 0;  // the step that current_ came from
  int steps_without_news_ = 0;
  // How far the newest controls were ahead of the world within this window
  int64_t least_ahead_ = 0;
  int64_t most_ahead_ = 0;
  int window_steps_ = 0;
};

}  // namespace mw3server
