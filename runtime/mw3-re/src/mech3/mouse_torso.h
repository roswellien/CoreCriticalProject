// Ours (PRECISE MOUSE, docs/input.md section 15): the torso turned by the mouse with the original's weight, while the
// reticle shows at once where the hand points.
//
// The original eases the torso's turn rate toward the mouse's at 6 a second. That is the same curve as turning, each
// step, a fixed part of the angle the torso still has to go, and written that way no motion is lost: the torso ends
// exactly where the hand pointed. The cockpit camera follows the torso with an easing of its own. The reticle leads
// the picture's centre by what both still have to turn, so the aim does not wait for either.
#pragma once

namespace mech3 {

// What one step gives one axis (yaw or pitch). Angles in radians, as the torso turns.
struct MouseTorsoStep {
  float dt = 0;
  float motion = 0;        // the mouse's turn this step
  float key_rate = 0;      // a held key's rate, radians a second; 0 without one
  float turn_scale = 1;    // the torso turns by this much of the rate it is handed (0.3 while zoomed)
  float room_low = 0;      // how far the torso may still turn each way before its limit
  float room_high = 0;
  float camera_follow = 0; // the part of its way to the torso the camera turns this step, 0..1
  float camera_bob = 0;    // the head's bob: the camera heads this many seconds of the handed rate past the torso
};

struct MouseTorsoAxis {
  float owed = 0;           // the hand's turn the torso has not made yet
  float keyed = 0;          // the keys' part of the rate, eased as the original's
  float rate = 0;           // the rate last handed to the torso
  float camera_behind = 0;  // the mouse's turn the torso made and the camera has not
  float camera_step = 0;    // what the camera turned of it in the last step
  float lead = 0;           // the hand's direction from the camera before that turn: the step aims through that camera
  float hand_ahead = 0;     // the hand's direction from the torso before that step's turn
  float left_low = 0, left_high = 0;  // how far the hand may still go before the torso's limit

  // Takes a step and gives the torso's rate. `current` is the rate the controls hold: one that is not the last given
  // was set by something else (a power-down's halt), and what was owed is dropped.
  float step(const MouseTorsoStep& s, float current);
  // A step in which the mouse does not turn the torso (`current` is the rate the controls eased themselves).
  void rest(float current, float camera_follow);
  // The hand's direction from the camera as drawn `alpha` (0..1) of the way through its last turn, with the mouse's
  // `motion` since the step.
  float drawn_lead(float motion, float alpha) const;
  float motion_taken(float motion) const;  // the part of `motion` short of the torso's limit
};

// Where the hand points on the picture, -1..1 of its half size from the middle, x right and y down.
struct ReticleLead {
  float yaw = 0;         // the hand's yaw from the camera, positive to the left
  float pitch = 0;       // the hand's pitch from the camera, positive up
  float hand_pitch = 0;  // the hand's pitch from level: the torso's yaw turns about the upright, not the picture's up
  float zoom[2] = {1, 1};     // the camera's 1 / tan(half its field of view), across and up
  float pointer[2] = {0, 0};  // where the reticle rests once the camera has arrived (view 3 parks it off the middle)
};
// Held to kMaxLead from `pointer`, its direction kept, and on the picture.
constexpr float kMaxLead = 0.6f;
void reticle_place(const ReticleLead& lead, float out[2]);

}  // namespace mech3
