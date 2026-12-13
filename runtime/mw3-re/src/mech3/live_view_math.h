#pragma once

#include "mech3/mech_control.h"
#include "mech3/mech_parts.h"

// Ours (#751 stage 1, experimental): the live view's math (live_view.h), apart
// from its runtime entry points so that the app's states, which name engine
// handles their own way, include only those.
//
// The split (owner's decision, 2026-11-30): with `s` the newest step's value,
// `next_still` the next step's result with no new mouse motion and
// `next_moved` with the motion read so far,
//     live = s + alpha * (next_still - s) + (next_moved - next_still)
// Keys, stick and momentum move in over the step (alpha); mouse motion counts
// at once. At alpha = 1 it is next_moved exactly, so nothing jumps at a step.
namespace mech3 {

// The player controls' eased look inputs after a step (MechControls' pitch,
// twist, axis_2c and axis_30) and the torso as the next step starts it.
struct LookState {
  float controls_pitch = 0, controls_twist = 0, controls_look_pitch = 0, controls_look_yaw = 0;
  TorsoAngles angles;
  bool pitch_lock = false;
  bool slow = false;      // the reticule zoomed in
  bool absolute = false;  // the torso's inputs are positions
  TorsoLimits torso, look;
};

// The targets the controls ease toward in the next step: read_axes' (mouse
// motion turned into rates, or the stick's positions), then the keys over them.
struct ControlTargets {
  float pitch = 0, twist = 0, look_pitch = 0, look_yaw = 0;
  PreciseEase straight;  // PRECISE MOUSE: the inputs the step takes without easing
};

struct LookStep {
  TorsoAngles angles;    // the torso's yaw, pitch and free look after the step
  TorsoInputs inputs;    // its twist_in, pitch_in, look_yaw and look_pitch
  bool clamped = false;  // the torso stopped at a limit
};

// The next step's PlayerControls::update easing (0x00427d60) and Torso::update
// mode 1 angles (0x00464e80), as the step computes them. Not for centring,
// which turns the legs: the live view stands aside then.
LookStep next_look(const LookState& state, const ControlTargets& targets, float dt);

// The split above for one angle. `clamp` (the rate mode) keeps it in
// low..high as the torso's steer does; the absolute mode has no clamp.
float live_angle(float newest, float next_still, float next_moved, float alpha, bool clamp, float low,
                 float high);
// The split for a rotation: slerp(newest, next_still, alpha) times the turn
// from next_still to next_moved. At alpha >= 1 it is next_moved.
void live_rotation(const float newest[4], const float next_still[4], const float next_moved[4], float alpha,
                   float out[4]);

}  // namespace mech3
