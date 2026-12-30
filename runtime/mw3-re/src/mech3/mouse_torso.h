// Ours (PRECISE MOUSE, docs/input.md section 15): the torso turned by the mouse with the original's weight, while the
// reticle shows at once where the hand points.
//
// The original eases the torso's turn rate toward the mouse's at 6 a second. That is the same curve as turning, each
// step, a fixed part of the angle the torso still has to go, and written that way no motion is lost: the torso ends
// exactly where the hand pointed. The cockpit camera follows the torso with an easing of its own. The reticle leads
// the picture's centre by what both still have to turn, so the aim does not wait for either.
#pragma once

namespace mech3 {

// What one step gives one axis (yaw or pitch). Angles in radians, before the zoom's slowing unless noted.
struct MouseTorsoStep {
  float dt = 0;
  float motion = 0;        // the mouse's turn this step
  float key_rate = 0;      // a held key's rate, radians a second; 0 without one
  float turn_scale = 1;    // the torso turns by this much of its rate (0.3 while zoomed)
  float room_low = 0;      // how far the torso may still turn each way before its limit
  float room_high = 0;
  float camera_follow = 0; // the part of its way to the torso the camera turns this step, 0..1
};

struct MouseTorsoAxis {
  float owed = 0;           // the hand's turn the torso has not made yet
  float keyed = 0;          // the keys' part of the rate, eased as the original's
  float rate = 0;           // the rate last handed to the torso
  float camera_behind = 0;  // the mouse's turn the torso made and the camera has not (as turned, after the zoom)
  float camera_step = 0;    // what the camera turned of it in the last step
  float lead = 0;           // the hand's direction from the camera before that turn: the step aims through that camera
  float left_low = 0, left_high = 0;  // how far the hand may still go before the torso's limit

  // Takes a step and gives the torso's rate. `current` is the rate the controls hold: one that is not the last given
  // was set by something else (a power-down's halt), and what was owed is dropped.
  float step(const MouseTorsoStep& s, float current);
  // A step in which the mouse does not turn the torso (`current` is the rate the controls eased themselves).
  void rest(float current, float camera_follow);
  // The hand's direction from the camera as drawn `alpha` (0..1) of the way through its last turn, with the mouse's
  // `motion` since the step.
  float drawn_lead(float motion, float turn_scale, float alpha) const;
};

// The reticle's place, -1..1 of the picture's half size, for a hand `yaw` and `pitch` off its middle. `zoom` is the
// camera's 1 / tan(half its field of view), across and up. Held to kMaxLead from the middle, its direction kept.
constexpr float kMaxLead = 0.6f;
void reticle_lead(float yaw, float pitch, const float zoom[2], float out[2]);

}  // namespace mech3
