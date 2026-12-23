#include "mech3/live_view.h"

#include <cmath>
#include <cstring>

#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/interp.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmath/zmth_vector.h"
#include "gamez/zutil/zfix.h"
#include "mech3/app_view.h"
#include "mech3/fixed_step.h"
#include "mech3/hud.h"
#include "mech3/live_view_math.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_move.h"
#include "mech3/mech_reader.h"
#include "mech3/player_view.h"

#pragma STDC FP_CONTRACT OFF

namespace mech3 {

LookStep next_look(const LookState& state, const ControlTargets& targets, float dt) {
  // PlayerControls::update's easing, in its order.
  float pitch = state.controls_pitch, twist = state.controls_twist;
  float look_pitch = state.controls_look_pitch, look_yaw = state.controls_look_yaw;
  controls_ease(pitch, targets.pitch, dt, targets.straight.pitch);
  controls_ease(twist, targets.twist, dt, targets.straight.twist);
  controls_ease(look_pitch, targets.look_pitch, dt, targets.straight.look);
  controls_ease(look_yaw, targets.look_yaw, dt, targets.straight.look);
  // animate_torso_hip hands them to the torso (set_twist, set_pitch).
  LookStep out;
  out.inputs = {twist, pitch, look_yaw, look_pitch};
  out.angles = state.angles;
  // Torso::update mode 1: the first pitch-lock levelling, then the angles.
  if (state.pitch_lock) {
    torso_update_pitch_level(dt, &out.angles.pitch);
    out.inputs.pitch = 0.0f;
  }
  TorsoStep step;
  step.dt = dt;
  step.pitch_lock = state.pitch_lock;
  step.slow = state.slow;
  step.approach_mode = state.absolute;
  step.rate = state.absolute ? kTorsoLevelRate : 0.0f;  // not centring: the live view stands aside then
  step.torso = state.torso;
  step.look = state.look;
  out.clamped = torso_player_angles(step, &out.inputs, &out.angles);
  return out;
}

float live_angle(float newest, float next_still, float next_moved, float alpha, bool clamp, float low,
                 float high) {
  if (alpha >= 1.0f) return next_moved;  // exact, so the step itself shows no jump
  float live = newest + alpha * (next_still - newest) + (next_moved - next_still);
  if (clamp) live = live > high ? high : live < low ? low : live;
  return live;
}

void live_rotation(const float newest[4], const float next_still[4], const float next_moved[4], float alpha,
                   float out[4]) {
  if (alpha >= 1.0f) {
    std::memcpy(out, next_moved, 4 * sizeof(float));
    return;
  }
  float base[4], still_inverse[4], mouse_turn[4];
  zmth::quat_slerp(newest, next_still, alpha, base);
  still_inverse[0] = next_still[0];
  for (int i = 1; i < 4; ++i) still_inverse[i] = -next_still[i];
  zmth::quat_mul(still_inverse, next_moved, mouse_turn);
  zmth::quat_mul(base, mouse_turn, out);
}

namespace {

// The command ids the player controls read (mech_control.cpp, docs/controls.md).
constexpr int kPitchUp = 4, kPitchDown = 5, kTwistLeft = 8, kTwistRight = 9;
constexpr float kTwistKey = 1.5f;  // 0x3fc00000, the twist keys' target
constexpr int kDead = 10, kFallenBack = 12, kFallenFront = 13;  // anim_state (mech_update.cpp)
constexpr int kCockpitCamera = 1;  // "attach"
// Torso mode (MouseMode 2): the mouse moves the reticle over the screen and
// gives the torso no twist or pitch (read_axes' view 2); the keys turn it.
constexpr int kTorsoModeView = 2;
constexpr float kStepSeconds = static_cast<float>(FixedStep::kStepSeconds);

bool g_enabled = false;
bool g_measuring = false;

// What a step left that the draw needs and the next step changes: the blended
// parts of the torso's rotation (its pose and shake), the body's turn and the
// camera's rotation.
struct StepRecord {
  bool valid = false;
  float pose[4] = {1, 0, 0, 0};  // Torso::rot
  float kick_twist = 0;
  float jolt_rotation[4] = {1, 0, 0, 0};
  Vec3 jolt_offset{};
  float orientation[4] = {1, 0, 0, 0};
  float yaw = 0, pitch = 0;
  float camera_final[4] = {1, 0, 0, 0};
};
StepRecord g_previous, g_newest;
LiveFrame g_frame;
LiveStep g_step;
bool g_zoom_aim_set = false;
HudReticle* g_moved_reticle = nullptr;  // draw_at's, put back by live_view_after_draw

void copy4(float* to, const float* from) { std::memcpy(to, from, 4 * sizeof(float)); }
float lerp(float a, float b, float t) { return a + (b - a) * t; }
void conjugate(const float q[4], float out[4]) { out[0] = q[0], out[1] = -q[1], out[2] = -q[2], out[3] = -q[3]; }

void normalize(float q[4]) {
  zmth::Quat n;
  zmth::quat_normalize({q[0], q[1], q[2], q[3]}, n);
  q[0] = n.w, q[1] = n.x, q[2] = n.y, q[3] = n.z;
}

void rotate(const float q[4], const float v[3], float out[3]) {
  zmth::Vec3 r;
  zmth::quat_rotate({q[0], q[1], q[2], q[3]}, {v[0], v[1], v[2]}, r);
  out[0] = r.x, out[1] = r.y, out[2] = r.z;
}

// The torso's shake without its turn: the arms' recoil twist, the jolt's spin
// and the shake spring's position, normalised as Torso::shake_q does.
void shake_alone(float kick_twist, const float jolt_rotation[4], const Vec3& jolt_offset, float out[4]) {
  const float identity[4] = {1, 0, 0, 0};
  torso_shake_q(identity, kick_twist, jolt_rotation, jolt_offset, out);
}

Mech* player_mech() { return world().player; }

// The cockpit camera viewing the player's own mech, else null.
CockpitCamera* cockpit_camera(PlayerView* view, Mech* mech) {
  if (!view || !mech || view->target != mech || !view->mode || view->mode->id != kCockpitCamera) return nullptr;
  return dynamic_cast<CockpitCamera*>(view->mode);
}

// Why the live view leaves this frame as the blend draws it (spec section 3,
// When it stands aside), judged from the newest step's state.
const char* stand_aside_reason(Mech* mech, PlayerView* view) {
  if (!mech || !view || !mech->torso || !mech->controls || !mech->torso->node || !mech->torso->rotation)
    return "no_player";
  if (mech->arena_bot) return "spectator";
  // A camera on anything but the player's own mech. On it, the cockpit gets
  // the camera live too and the others the torso and reticle alone.
  if (view->target != mech) return "camera";
  if (mech->anim_state == kDead) return "dead";
  if (mech->anim_state == kFallenBack || mech->anim_state == kFallenFront) return "fallen";
  if (!mech->actions.empty()) return "acting";
  if (mech->is_powered_down()) return "powered_down";
  if (mech->torso->mode != 1) return "torso_mode";
  if (mech->torso->centring != 0) return "centring";
  if (!g_previous.valid || !g_newest.valid) return "history";
  return nullptr;
}

// The reticule zoomed in (the HUD's +0x1514 bit 4 clear): mech_part_update's slow_turn.
bool slow_turn(Mech& mech) {
  void* screen = &mech == world().player && heat_calls().screen ? heat_calls().screen(mech) : nullptr;
  return screen && part_calls().screen_flags && !(part_calls().screen_flags(screen) & 0x10);
}

LookState newest_look(Mech& mech) {
  const MechControls& controls = *mech.controls;
  const Torso& torso = *mech.torso;
  LookState s;
  s.controls_pitch = controls.pitch;
  s.controls_twist = controls.twist;
  s.controls_look_pitch = controls.axis_2c;
  s.controls_look_yaw = controls.axis_30;
  s.angles = {torso.yaw, torso.pitch, torso.look_yaw_angle, torso.look_pitch_angle};
  s.pitch_lock = torso.pitch_lock;
  s.slow = slow_turn(mech);
  s.absolute = torso.absolute;
  // The limits as Torso::update reads them: the definition's, then the
  // cockpit camera's free-look limits over a copy.
  const MechDfn* dfn = update_calls().dfn ? update_calls().dfn(mech) : mech_dfn(mech.pilot->roster);
  s.torso = {dfn->get<float>(0x174), dfn->get<float>(0x178), dfn->get<float>(0x17c)};
  s.look = s.torso;
  if (part_calls().look_limits) part_calls().look_limits(mech, &s.look.max_yaw, &s.look.max_pitch, &s.look.min_pitch);
  return s;
}

bool command_held(int command) {
  const uint32_t state = controls_calls().command ? controls_calls().command(command) : zin::command(command);
  return (state & 3) != 0;
}

// The next step's control targets, with no new mouse motion (`still`) and with
// the motion read so far (`moved`): read_axes' (0x00427870), then the keys.
void control_targets(const MechControls& controls, const zin::MouseInfo& motion, ControlTargets* still,
                     ControlTargets* moved) {
  const AxisBinding* axes = axis_bindings();
  const bool mouse_axes = axes[2].source >= 9 && axes[1].source >= 9;
  if (mouse_axes) {
    const zin::MouseInfo no_motion{};
    mouse_look_targets(controls.view, axes[1].delta(nullptr, &no_motion), axes[2].delta(nullptr, &no_motion),
                       kStepSeconds, &still->pitch, &still->twist, &still->look_pitch, &still->look_yaw);
    mouse_look_targets(controls.view, axes[1].delta(nullptr, &motion), axes[2].delta(nullptr, &motion),
                       kStepSeconds, &moved->pitch, &moved->twist, &moved->look_pitch, &moved->look_yaw);
  } else {
    // A stick's positions, as read_axes' other branch reads them (its look
    // return and hat commands aside). The same either way: no mouse motion.
    const auto* joy = static_cast<const platform::JoyState*>(controls_calls().joy_state ? controls_calls().joy_state()
                                                                                         : zin::joy_state());
    const zin::MouseInfo* mouse = zin::mouse_info();
    const bool stick_present = controls_calls().joy_present ? controls_calls().joy_present() : zin::joy_present();
    const bool no_stick = zfix::options().fixed && !stick_present;
    const auto bound = [&](const AxisBinding& a) { return a.source != 0 && !(no_stick && a.source <= 8); };
    const auto clamp1 = [](float v) { return v > 1.0f ? 1.0f : !(v >= -1.0f) ? -1.0f : v; };
    if (bound(axes[1])) {
      still->twist = clamp1(axes[1].value(joy, mouse));
      if (controls.view == 1) still->look_yaw = still->twist, still->twist = 0.0f;
    }
    if (bound(axes[2])) {
      still->pitch = clamp1(axes[2].value(joy, mouse));
      if (controls.view == 1) still->look_pitch = still->pitch, still->pitch = 0.0f;
    }
    *moved = *still;
  }
  const bool pitch_key_held = command_held(kPitchUp) || command_held(kPitchDown);
  const bool twist_key_held = command_held(kTwistLeft) || command_held(kTwistRight);
  for (ControlTargets* t : {still, moved}) {
    if (command_held(kTwistLeft)) t->twist = kTwistKey;
    else if (command_held(kTwistRight)) t->twist = -kTwistKey;
    if (command_held(kPitchUp)) t->pitch = 1.0f;
    else if (command_held(kPitchDown)) t->pitch = -1.0f;
    t->straight = controls_precise_ease(controls.view, pitch_key_held, twist_key_held);
  }
}

// The camera's rotation after the next step, in the newest step's frame (its
// body turn and shake), with the torso as `next` leaves it: CockpitCamera's
// aim, then PlayerView::place_look's easing and the mode's delta.
void next_camera(Mech& mech, PlayerView& view, CockpitCamera& camera, const LookState& state, const LookStep& next,
                 float out[4]) {
  const Torso& torso = *mech.torso;
  float turn[4], aim[4], held[4];
  torso_yaw_pitch(next.angles.yaw, next.angles.pitch, turn);
  torso_shake_q(turn, torso.kick_twist, torso.jolt_q, torso.jolt_pos, aim);
  torso_yaw_pitch(next.angles.look_yaw + next.angles.yaw, next.angles.look_pitch + next.angles.pitch, held);
  CockpitInputs in;
  in.orientation = mech.orientation;
  in.aim = aim;
  in.held = torso.view_aim ? held : nullptr;
  ViewHooks& hooks = view_hooks();
  if (hooks.head_bob()) {
    in.head_bob = true;
    in.head_bob_scale = hooks.head_bob_scale();
    in.bob[0] = mech.vec_58.x, in.bob[1] = mech.vec_58.y, in.bob[2] = mech.vec_58.z;
    // 0x00465900 and 0x004658c0 read the torso's members after its update,
    // whose limits are then the free look's.
    const bool yaw_at_limit = -state.look.max_yaw == next.angles.yaw || next.angles.yaw == state.look.max_yaw;
    const bool pitch_at_limit = next.angles.pitch == state.look.min_pitch || next.angles.pitch == state.look.max_pitch;
    in.torso_pitch_rate = yaw_at_limit ? 0.0f : next.inputs.twist;
    in.torso_yaw_rate = pitch_at_limit ? 0.0f : next.inputs.pitch;
  }
  float target[4], offset[3], look[4];
  camera.look_target(in, 0.0f, target, offset);
  PlayerView::look_step(view.look_q, target, view.dt, camera.look_rate, look);
  zmth::quat_mul(look, camera.delta_rot, out);
}

// Torso mode's reticle after the next step: read_axes' view 2 reads the
// mouse's position through the bound axes (look_x, look_y) and player_frame
// places the reticle there. `next` is the position the next read leaves
// (zin::mouse_peek), so no blend is needed: with no motion the reticle stays
// where the step put it, and the live place is the next step's. False in
// any other view or with the stick's axes, where the step's place stays.
bool next_reticle(const MechControls& controls, const zin::MouseInfo& next, float* x, float* y) {
  const AxisBinding* axes = axis_bindings();
  const bool mouse_axes = axes[2].source >= 9 && axes[1].source >= 9;
  if (controls.view != kTorsoModeView || !mouse_axes) return false;
  *x = axes[1].value(nullptr, &next);
  *y = axes[2].value(nullptr, &next);
  return true;
}

// Only the reticle's place, the zoom window round it and where that window
// looks are drawn live; its aim, colour and the weapons stay the step's.
// live_view_after_draw puts them back. The look replaces the cockpit path's
// turned step point: it goes through the moved reticle in the drawn camera,
// so it covers the camera's turn too.
void draw_reticle_live(void* screen, bool live_reticle, float x, float y) {
  if (!screen || !live_reticle) return;
  HudReticle& reticle = static_cast<Hud*>(screen)->reticle;
  reticle.draw_at(x, y);
  g_moved_reticle = &reticle;
  float zoom_look[3];
  reticle.drawn_aim_point(zoom_look);
  HudZoomWindow::set_drawn_aim(zoom_look);
  g_zoom_aim_set = true;
}

void pitch_and_yaw(const float q[4], float* pitch, float* yaw) {
  float angles[3];
  camera_euler(q, angles);
  *pitch = angles[0];
  *yaw = angles[1];
}

}  // namespace

void live_view_set_enabled(bool on) { g_enabled = on; }
bool live_view_enabled() { return g_enabled; }
void live_view_set_measuring(bool on) { g_measuring = on; }
bool live_view_active() { return g_enabled || g_measuring; }

void live_view_reset() {
  g_previous = StepRecord{};
  g_newest = StepRecord{};
  g_step = LiveStep{};
}

void live_view_after_step() {
  Mech* mech = player_mech();
  PlayerView* view = program_view();
  StepRecord now;
  if (mech && view && mech->torso) {
    const Torso& torso = *mech->torso;
    now.valid = true;
    copy4(now.pose, torso.rot);
    now.kick_twist = torso.kick_twist;
    copy4(now.jolt_rotation, torso.jolt_q);
    now.jolt_offset = torso.jolt_pos;
    copy4(now.orientation, mech->orientation);
    now.yaw = torso.yaw;
    now.pitch = torso.pitch;
    copy4(now.camera_final, view->final_q);
  }
  g_previous = now.valid ? g_newest : StepRecord{};
  g_newest = now;
  g_step = LiveStep{};
  g_step.valid = now.valid;
  if (!now.valid) return;
  g_step.yaw = now.yaw;
  g_step.pitch = now.pitch;
  pitch_and_yaw(now.camera_final, &g_step.camera_pitch, &g_step.camera_yaw);
  const Torso& torso = *mech->torso;
  const Vec3& spin = torso.jolt_spin;
  g_step.jolt_spin = std::sqrt(spin.x * spin.x + spin.y * spin.y + spin.z * spin.z);
  g_step.kick = torso.kick;
  g_step.kick_twist = torso.kick_twist;
  g_step.blocked = mech->blocked[0] || mech->blocked[1] || mech->blocked[2] || mech->blocked[3];
  g_step.yaw_rate = mech->vec_58.y;
  g_step.anim_state = mech->anim_state;
  g_step.view = mech->controls ? mech->controls->view : 0;
  g_step.camera_mode = view->mode ? view->mode->id : -1;
  if (mech->controls && mech->pilot) {
    // The definition's limits: the torso's own members hold the free look's after its update.
    const MechDfn* dfn = update_calls().dfn ? update_calls().dfn(*mech) : mech_dfn(mech->pilot->roster);
    const float max_yaw = dfn->get<float>(0x174), max_pitch = dfn->get<float>(0x178);
    const float min_pitch = dfn->get<float>(0x17c);
    g_step.at_limit = torso.yaw >= max_yaw || torso.yaw <= -max_yaw || torso.pitch >= max_pitch ||
                      torso.pitch <= min_pitch;
  }
}

const LiveStep& live_view_last_step() { return g_step; }

const LiveFrame& live_view_before_draw(float alpha) {
  g_frame = LiveFrame{};
  g_frame.alpha = alpha;
  Mech* mech = player_mech();
  PlayerView* view = program_view();
  g_frame.skip = stand_aside_reason(mech, view);
  if (g_previous.valid && g_newest.valid) {
    g_frame.blended_yaw = lerp(g_previous.yaw, g_newest.yaw, alpha);
    g_frame.blended_pitch = lerp(g_previous.pitch, g_newest.pitch, alpha);
    float blended_camera[4];
    zmth::quat_slerp(g_previous.camera_final, g_newest.camera_final, alpha, blended_camera);
    pitch_and_yaw(blended_camera, &g_frame.blended_camera_pitch, &g_frame.blended_camera_yaw);
  }
  if (g_frame.skip) return g_frame;
  Mech& m = *mech;
  Torso& torso = *m.torso;
  // The cockpit camera at the eye gets the camera live too. Any other camera
  // on the player's mech (tether and the rest, which ease after the mech
  // anyway) keeps its blended place and turn: the torso and reticle alone.
  CockpitCamera* cockpit = cockpit_camera(view, mech);
  const bool camera_live = cockpit && !cockpit->fixed && view->dist == 0.0f;
  g_frame.camera_live = camera_live;

  // The newest step's look and the next step's, without and with the motion
  // the next poll will read.
  zin::MouseInfo motion;
  zin::mouse_peek(&motion);
  g_frame.mouse_dx = motion.dx;
  g_frame.mouse_dy = motion.dy;
  const LookState state = newest_look(m);
  ControlTargets still_targets, moved_targets;
  control_targets(*m.controls, motion, &still_targets, &moved_targets);
  const LookStep still = next_look(state, still_targets, kStepSeconds);
  const LookStep moved = next_look(state, moved_targets, kStepSeconds);
  const bool clamp = !state.absolute;
  TorsoAngles live;
  live.yaw = live_angle(state.angles.yaw, still.angles.yaw, moved.angles.yaw, alpha, clamp, -state.torso.max_yaw,
                        state.torso.max_yaw);
  live.pitch = live_angle(state.angles.pitch, still.angles.pitch, moved.angles.pitch, alpha, clamp,
                          state.torso.min_pitch, state.torso.max_pitch);
  live.look_yaw = live_angle(state.angles.look_yaw, still.angles.look_yaw, moved.angles.look_yaw, alpha, clamp,
                             -state.look.max_yaw, state.look.max_yaw);
  live.look_pitch = live_angle(state.angles.look_pitch, still.angles.look_pitch, moved.angles.look_pitch, alpha,
                               clamp, state.look.min_pitch, state.look.max_pitch);
  g_frame.live_yaw = live.yaw;
  g_frame.live_pitch = live.pitch;
  g_frame.predicted_yaw = moved.angles.yaw;
  g_frame.predicted_pitch = moved.angles.pitch;

  // The torso drawn: the pose and shake blended between the last two steps,
  // as the blend draws them, around the live turn (Torso::node_changed).
  float live_turn[4], drawn_pose[4], drawn_jolt[4], drawn_shake[4];
  torso_yaw_pitch(live.yaw, live.pitch, live_turn);
  zmth::quat_slerp(g_previous.pose, g_newest.pose, alpha, drawn_pose);
  zmth::quat_slerp(g_previous.jolt_rotation, g_newest.jolt_rotation, alpha, drawn_jolt);
  const float drawn_kick = lerp(g_previous.kick_twist, g_newest.kick_twist, alpha);
  const Vec3 drawn_offset{lerp(g_previous.jolt_offset.x, g_newest.jolt_offset.x, alpha),
                          lerp(g_previous.jolt_offset.y, g_newest.jolt_offset.y, alpha),
                          lerp(g_previous.jolt_offset.z, g_newest.jolt_offset.z, alpha)};
  torso_shake_q(live_turn, drawn_kick, drawn_jolt, drawn_offset, drawn_shake);
  float local[12];
  torso_rotation(drawn_pose, drawn_shake, local);
  // The translation as the blend left it: the turn doesn't move the node.
  std::memcpy(local + 9, torso.rotation + 9, 3 * sizeof(float));

  float reticle_x = 0, reticle_y = 0;
  const bool live_reticle = next_reticle(*m.controls, motion, &reticle_x, &reticle_y);
  if (live_reticle) {
    const float* step_look = m.controls->look_position();
    g_frame.reticle = true;
    g_frame.live_reticle_x = reticle_x;
    g_frame.live_reticle_y = reticle_y;
    g_frame.step_reticle_x = step_look ? step_look[0] : 0.0f;
    g_frame.step_reticle_y = step_look ? step_look[1] : 0.0f;
  }
  void* screen = heat_calls().screen ? heat_calls().screen(m) : nullptr;
  if (!camera_live) {
    // The camera as the blend draws it, for the trace.
    g_frame.live_camera_yaw = g_frame.blended_camera_yaw;
    g_frame.live_camera_pitch = g_frame.blended_camera_pitch;
    if (!g_enabled) return g_frame;
    if (!zcls::interp::set_drawn_local(static_cast<zcls::Node*>(torso.node), local)) {
      g_frame.skip = "interp";
      return g_frame;
    }
    draw_reticle_live(screen, live_reticle, reticle_x, reticle_y);
    return g_frame;
  }
  CockpitCamera& camera = *cockpit;

  // The camera after the next step in the newest step's frame, then split.
  float camera_still[4], camera_moved[4], camera_live_turn[4];
  next_camera(m, *view, camera, state, still, camera_still);
  next_camera(m, *view, camera, state, moved, camera_moved);
  live_rotation(view->final_q, camera_still, camera_moved, alpha, camera_live_turn);
  pitch_and_yaw(camera_moved, &g_frame.predicted_camera_pitch, &g_frame.predicted_camera_yaw);
  // Into the drawn frame. The body is drawn blended, so its turn is taken
  // from the newest step's to the blended one's (`body`). The shake is drawn
  // blended too: the newest step's shake in the aim is swapped for the
  // blended one, about the live turn (`shake_swap`; none for a held view,
  // whose aim has no shake).
  float drawn_orientation[4], newest_inverse[4], body[4];
  zmth::quat_slerp(g_previous.orientation, g_newest.orientation, alpha, drawn_orientation);
  conjugate(m.orientation, newest_inverse);
  zmth::quat_mul(drawn_orientation, newest_inverse, body);
  float shake_swap[4] = {1, 0, 0, 0};
  if (!torso.view_aim) {
    float newest_shake[4], blended_shake[4], newest_shake_inverse[4], frame[4], frame_inverse[4], a[4], b[4];
    shake_alone(torso.kick_twist, torso.jolt_q, torso.jolt_pos, newest_shake);
    shake_alone(drawn_kick, drawn_jolt, drawn_offset, blended_shake);
    conjugate(newest_shake, newest_shake_inverse);
    zmth::quat_mul(m.orientation, live_turn, frame);
    conjugate(frame, frame_inverse);
    zmth::quat_mul(frame, blended_shake, a);
    zmth::quat_mul(a, newest_shake_inverse, b);
    zmth::quat_mul(b, frame_inverse, shake_swap);
  }
  float with_shake[4], drawn_camera[4];
  zmth::quat_mul(shake_swap, camera_live_turn, with_shake);
  zmth::quat_mul(body, with_shake, drawn_camera);
  pitch_and_yaw(drawn_camera, &g_frame.live_camera_pitch, &g_frame.live_camera_yaw);
  if (!g_enabled) return g_frame;  // measuring only: nothing drawn differently

  auto* torso_node = static_cast<zcls::Node*>(torso.node);
  if (!zcls::interp::set_drawn_local(torso_node, local)) {
    g_frame.skip = "interp";
    return g_frame;
  }
  // The camera's place: the drawn torso node's (the arms and cockpit hang
  // under it) plus the eye offset turned by the drawn aim, as
  // CockpitCamera::update places it at distance 0.
  float at[3], aim_drawn[4], eye[3], place[3], angles[3];
  zcls::node_world_position(torso_node, at);
  zmth::quat_mul(drawn_orientation, drawn_shake, aim_drawn);
  normalize(aim_drawn);
  rotate(aim_drawn, camera.desired_pos, eye);
  for (int i = 0; i < 3; ++i) place[i] = at[i] + eye[i];
  camera_euler(drawn_camera, angles);
  zcls::interp::set_drawn_camera(static_cast<zcls::Node*>(view->camera), place, angles);
  // The zoom window aims where the drawn camera looks: the step's reticle
  // point turned with the camera's change from the step's rotation.
  if (screen) {
    const Hud& hud = *static_cast<const Hud*>(screen);
    const float from_step[3] = {hud.reticle.hit.point.x - view->pos[0], hud.reticle.hit.point.y - view->pos[1],
                                hud.reticle.hit.point.z - view->pos[2]};
    float step_inverse[4], turn[4], turned[3], aim_point[3];
    conjugate(view->final_q, step_inverse);
    zmth::quat_mul(drawn_camera, step_inverse, turn);
    rotate(turn, from_step, turned);
    for (int i = 0; i < 3; ++i) aim_point[i] = place[i] + turned[i];
    HudZoomWindow::set_drawn_aim(aim_point);
    g_zoom_aim_set = true;
  }
  draw_reticle_live(screen, live_reticle, reticle_x, reticle_y);
  return g_frame;
}

void live_view_after_draw() {
  if (g_moved_reticle) {
    g_moved_reticle->draw_back();
    g_moved_reticle = nullptr;
  }
  if (!g_zoom_aim_set) return;
  HudZoomWindow::set_drawn_aim(nullptr);
  g_zoom_aim_set = false;
}

}  // namespace mech3
