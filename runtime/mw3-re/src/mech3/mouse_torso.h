// Ours (PRECISE MOUSE, docs/input.md section 15): the torso turned by the mouse with the original's weight.
//
// The original eases the torso's turn rate toward the mouse's at 6 a second. That is the same curve as turning, each
// step, a fixed part of the angle the torso still has to go, and written that way no motion is lost: the torso ends
// exactly as far round as the mouse asked. The reticle stays with the view and the arms with the torso, as in the
// original, so a shot goes where the mech points and not where the hand has got to.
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
};

struct MouseTorsoAxis {
  float owed = 0;           // the hand's turn the torso has not made yet
  float keyed = 0;          // the keys' part of the rate, eased as the original's
  float rate = 0;           // the rate last handed to the torso

  // Takes a step and gives the torso's rate. `current` is the rate the controls hold: one that is not the last given
  // was set by something else (a power-down's halt), and what was owed is dropped.
  float step(const MouseTorsoStep& s, float current);
  // A step in which the mouse does not turn the torso (`current` is the rate the controls eased themselves).
  void rest(float current);
};

}  // namespace mech3
