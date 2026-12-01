#pragma once
#include <cstdint>

// Ours (#751 stage 1, experimental, not merged): the live view test build.
// With the fixed 1/30 s step (#485) a drawn frame shows the last two steps
// blended, so the player's mouse look reaches the screen a step or more late.
// With --cc-live-view each drawn frame instead shows the player's torso turn,
// free look and cockpit camera from the newest step plus the input read so
// far, computed with the step's own math (live_view_math.h). It writes only
// draw-only state through zcls::interp, which restore puts back, so the
// simulation never sees it.
namespace mech3 {

// What one drawn frame did, for the latency trace (latency_trace.h).
struct LiveFrame {
  const char* skip = nullptr;  // why the live view stood aside; null when it ran
  float alpha = 0;
  int32_t mouse_dx = 0, mouse_dy = 0;  // the unread motion, after zInput's acceleration
  float live_yaw = 0, live_pitch = 0, blended_yaw = 0, blended_pitch = 0;
  float live_camera_yaw = 0, live_camera_pitch = 0, blended_camera_yaw = 0, blended_camera_pitch = 0;
  // The live values at alpha = 1 with this frame's input: the live view's
  // guess at the next step's result (the trace's prediction_miss).
  float predicted_yaw = 0, predicted_pitch = 0, predicted_camera_yaw = 0, predicted_camera_pitch = 0;
};

// What a step left, for the latency trace.
struct LiveStep {
  bool valid = false;
  float yaw = 0, pitch = 0, camera_yaw = 0, camera_pitch = 0;
};

void live_view_set_enabled(bool on);  // --cc-live-view
bool live_view_enabled();
// The trace measures with the live view on or off: the history is kept and
// the live values computed either way, but only written while enabled.
void live_view_set_measuring(bool on);
// Either of the two: the only check the step and draw paths make.
bool live_view_active();
// A mission start or a return from the pause menu: the history goes.
void live_view_reset();
// After each step's interp::record.
void live_view_after_step();
const LiveStep& live_view_last_step();
// After interp::apply, before the draw.
const LiveFrame& live_view_before_draw(float alpha);
// After the draw, before interp::restore.
void live_view_after_draw();

}  // namespace mech3
