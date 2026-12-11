#pragma once
#include <cstdint>

// Ours (#751 stage 1, experimental, not merged): the live view test build.
// With the fixed 1/30 s step (#485) a drawn frame shows the last two steps
// blended, so the player's mouse look reaches the screen a step or more late.
// With --cc-live-view each drawn frame instead shows the player's torso turn,
// free look and cockpit camera from the newest step plus the input read so
// far, computed with the step's own math (live_view_math.h), and in torso
// mode the reticle where the next read leaves the mouse. It writes only
// draw-only state, through zcls::interp (which restore puts back) and the
// reticle's draw_at (which live_view_after_draw puts back), so the
// simulation never sees it.
namespace mech3 {

// What one drawn frame did, for the latency trace (latency_trace.h).
struct LiveFrame {
  const char* skip = nullptr;  // why the live view stood aside; null when it ran
  // The cockpit camera drawn live. Off in the other cameras (tether and the
  // rest), which keep the blend: live_camera_* are then the blended values.
  bool camera_live = false;
  float alpha = 0;
  int32_t mouse_dx = 0, mouse_dy = 0;  // the unread motion, after zInput's acceleration
  float live_yaw = 0, live_pitch = 0, blended_yaw = 0, blended_pitch = 0;
  float live_camera_yaw = 0, live_camera_pitch = 0, blended_camera_yaw = 0, blended_camera_pitch = 0;
  // The live values at alpha = 1 with this frame's input: the live view's
  // guess at the next step's result (the trace's prediction_miss).
  float predicted_yaw = 0, predicted_pitch = 0, predicted_camera_yaw = 0, predicted_camera_pitch = 0;
  // Torso mode's reticle, -1..1 of the display's half size: where the live
  // view draws it and where the newest step placed it. Only when `reticle`.
  bool reticle = false;
  float live_reticle_x = 0, live_reticle_y = 0, step_reticle_x = 0, step_reticle_y = 0;
};

// What a step left, for the latency trace. The rest is what the trace's
// events are worked out from, comparing two steps (no hook in the simulation).
struct LiveStep {
  bool valid = false;
  float yaw = 0, pitch = 0, camera_yaw = 0, camera_pitch = 0;
  float jolt_spin = 0;            // the torso's jolt spin's length: grows on a hit
  float kick = 0, kick_twist = 0;  // the arms' recoil: grows on firing
  bool blocked = false;           // Collide held the mech (blocked[0..3])
  float yaw_rate = 0;             // vec_58.y, the body's collision turn
  int32_t anim_state = 0;
  int32_t view = 0;               // the controls' view state
  int32_t camera_mode = -1;       // the view's camera mode id
  bool at_limit = false;          // the torso's yaw or pitch at a limit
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
