// #751 stage 1, the live view test build: its preview of the next step must be
// exactly what the step will compute. These tests pin the pieces against the
// step's own code.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "check.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zutil/zfix.h"
#include "mech3/live_view_math.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "mech3/mech_move.h"
#include "mech3/mech_reader.h"

namespace {

// A mouse that hands out whole counts once, as SdlInput does: mouse_state
// consumes them, peek_mouse_motion only looks.
class PendingMouse final : public platform::Input {
 public:
  PendingMouse() : saved_(std::move(zin::state())) {
    zin::reset_state();
    zin::state().di = this;
    zin::state().mouse_open = true;
    zin::state().mouse_acquired = 1;
    zin::mouse_set_screen(640, 480);
  }
  ~PendingMouse() override { zin::state() = std::move(saved_); }
  bool open(Device) override { return true; }
  void close(Device) override {}
  int32_t acquire(Device) override { return 0; }
  int32_t unacquire(Device) override { return 0; }
  void set_cooperative_level(Device, uint32_t) override {}
  int32_t keyboard_data(platform::KeyEvent*, uint32_t* count) override { return *count = 0, 0; }
  int32_t joystick_state(platform::JoyState*) override { return kNotAcquired; }
  int32_t mouse_state(platform::MouseState* out) override {
    *out = platform::MouseState{};
    out->x = pending_x, out->y = pending_y;
    pending_x = pending_y = 0;
    take_exact();
    pending_exact_x = pending_exact_y = 0;
    return 0;
  }
  int32_t peek_mouse_motion(platform::MouseState* out) override {
    *out = platform::MouseState{};
    out->x = pending_x, out->y = pending_y;
    return 0;
  }
  // PRECISE MOUSE: the read's motion before its whole-count cut, as SdlInput
  // keeps it: mouse_state hands it to mouse_exact, the peek only looks.
  bool mouse_exact(float* x, float* y) override {
    *x = read_exact_x, *y = read_exact_y;
    return true;
  }
  bool peek_mouse_exact(float* x, float* y) override {
    *x = pending_exact_x, *y = pending_exact_y;
    return true;
  }
  void take_exact() { read_exact_x = pending_exact_x, read_exact_y = pending_exact_y; }
  int32_t pending_x = 0, pending_y = 0;
  float pending_exact_x = 0, pending_exact_y = 0, read_exact_x = 0, read_exact_y = 0;

 private:
  zin::State saved_;
};

struct PeekCase {
  int32_t counts_x, counts_y;
  float accel, carried_x, carried_y;
};

}  // namespace

TEST(live_view_mouse_peek_matches_the_next_read_and_changes_nothing) {
  const PeekCase cases[] = {
      {0, 0, 1.3f, 0.0f, 0.0f},   {1, -1, 1.3f, 0.0f, 0.0f},   {1, 1, 0.6f, 0.0f, 0.0f},
      {1, 1, 0.6f, 0.5f, -0.5f},  {12, 0, 1.3f, 0.7f, 0.0f},   {-30, 4, 1.3f, -0.9f, 0.3f},
      {3, -7, 2.25f, 0.99f, -0.99f}, {0, 0, 1.3f, 0.95f, -0.95f},
  };
  for (const PeekCase& c : cases) {
    PendingMouse mouse;
    zin::State& s = zin::state();
    zin::mouse_set_accel(c.accel, c.accel);
    s.frac_x = c.carried_x, s.frac_y = c.carried_y;
    mouse.pending_x = c.counts_x, mouse.pending_y = c.counts_y;
    const zin::MouseInfo before = s.mouse;
    zin::MouseInfo first, second;
    zin::mouse_peek(&first);
    zin::mouse_peek(&second);
    // Nothing the next read depends on moved.
    EXPECT(s.frac_x == c.carried_x && s.frac_y == c.carried_y);
    EXPECT(s.mouse.x == before.x && s.mouse.dx == before.dx && s.mouse.fdx == before.fdx);
    EXPECT(mouse.pending_x == c.counts_x && mouse.pending_y == c.counts_y);
    zin::mouse_read(false);
    for (const zin::MouseInfo* peek : {&first, &second}) {
      EXPECT(peek->dx == s.mouse.dx && peek->dy == s.mouse.dy);
      EXPECT(peek->fdx == s.mouse.fdx && peek->fdy == s.mouse.fdy);
    }
  }
}

// Torso mode draws the reticle where the next read leaves the mouse, so the
// peek's position must be that read's, clamp to the screen included.
TEST(live_view_mouse_peek_gives_the_position_the_next_read_leaves) {
  struct PositionCase {
    int32_t start_x, start_y, counts_x, counts_y;
    uint32_t no_clamp;
  };
  const PositionCase cases[] = {
      {320, 240, 0, 0, 0},  {320, 240, 12, -7, 0},  {635, 3, 12, -7, 0},
      {2, 476, -30, 9, 0},  {635, 3, 12, -7, 1},    {639, 479, 1, 1, 0},
  };
  for (const PositionCase& c : cases) {
    PendingMouse mouse;
    zin::State& s = zin::state();
    zin::mouse_set_accel(1.3f, 1.3f);
    s.no_clamp = c.no_clamp;
    s.mouse.x = c.start_x, s.mouse.y = c.start_y;
    s.mouse.fx = static_cast<float>(c.start_x - s.centre_x) * s.scale_x;
    s.mouse.fy = static_cast<float>(c.start_y - s.centre_y) * s.scale_y;
    mouse.pending_x = c.counts_x, mouse.pending_y = c.counts_y;
    zin::MouseInfo peek;
    zin::mouse_peek(&peek);
    EXPECT(s.mouse.x == c.start_x && s.mouse.y == c.start_y);
    zin::mouse_read(false);
    EXPECT(peek.x == s.mouse.x && peek.y == s.mouse.y);
    EXPECT(peek.fx == s.mouse.fx && peek.fy == s.mouse.fy);
  }
}

// With PRECISE MOUSE the read moves the position by the unrounded motion and
// keeps its fraction; the peek must give that read's motion and place too.
TEST(live_view_mouse_peek_matches_the_next_precise_read) {
  struct PreciseCase {
    int32_t start_x, counts_x;
    float exact_x, exact_y, position_fraction;
  };
  const PreciseCase cases[] = {
      {320, 0, 0.4f, -0.3f, 0.0f}, {320, 1, 1.45f, 0.2f, 0.7f}, {638, 2, 2.6f, -1.9f, 0.5f},
      {1, -3, -3.2f, 0.75f, 0.25f},
  };
  const zfix::Options saved = zfix::options();
  zfix::options().fixed = true;
  zfix::options().precise_mouse = true;
  for (const PreciseCase& c : cases) {
    PendingMouse mouse;
    zin::State& s = zin::state();
    zin::mouse_set_accel(1.3f, 1.3f);
    s.mouse.x = c.start_x, s.mouse.y = 240;
    s.pos_frac_x = c.position_fraction, s.pos_frac_y = c.position_fraction;
    mouse.pending_x = c.counts_x;
    mouse.pending_exact_x = c.exact_x, mouse.pending_exact_y = c.exact_y;
    zin::MouseInfo peek;
    zin::mouse_peek(&peek);
    EXPECT(s.mouse.x == c.start_x && s.pos_frac_x == c.position_fraction);
    zin::mouse_read(false);
    EXPECT(s.exact);
    EXPECT(peek.x == s.mouse.x && peek.y == s.mouse.y);
    EXPECT(peek.fdx == s.mouse.fdx && peek.fdy == s.mouse.fdy);
    EXPECT(peek.fx == s.mouse.fx && peek.fy == s.mouse.fy);
  }
  zfix::options() = saved;
}

// PRECISE MOUSE's choice of what the step takes straight, for the live view.
TEST(live_view_precise_ease_follows_the_option_view_and_keys) {
  const zfix::Options saved = zfix::options();
  mech3::AxisBinding* axes = mech3::axis_table().axes;
  const int32_t kept_twist_source = axes[1].source, kept_pitch_source = axes[2].source;
  axes[1].source = 9, axes[2].source = 10;  // both look axes on the mouse
  zfix::options().fixed = true;
  zfix::options().precise_mouse = false;
  const mech3::PreciseEase off = mech3::controls_precise_ease(0, false, false);
  EXPECT(!off.pitch && !off.twist && !off.look);
  zfix::options().precise_mouse = true;
  for (int32_t view : {0, 1, 3}) {
    const mech3::PreciseEase on = mech3::controls_precise_ease(view, false, false);
    EXPECT(on.pitch && on.twist && on.look);
  }
  const mech3::PreciseEase torso_mode = mech3::controls_precise_ease(2, false, false);
  EXPECT(!torso_mode.pitch && !torso_mode.twist && !torso_mode.look);
  const mech3::PreciseEase keys = mech3::controls_precise_ease(0, true, true);
  EXPECT(!keys.pitch && !keys.twist && keys.look);
  axes[2].source = 2;  // pitch on a stick: the stick eases, so nothing is straight
  const mech3::PreciseEase stick = mech3::controls_precise_ease(0, false, false);
  EXPECT(!stick.pitch && !stick.twist && !stick.look);
  axes[1].source = kept_twist_source, axes[2].source = kept_pitch_source;
  zfix::options() = saved;
}

namespace {

constexpr float kStep = 1.0f / 30.0f;
// A mech's torso limits (the definition's +0x174, +0x178, +0x17c) and the
// cockpit camera's narrower free-look ones.
constexpr float kMaxYaw = 1.2f, kMaxPitch = 0.5f, kMinPitch = -0.3f;
constexpr float kLookYaw = 0.9f, kLookUp = 0.4f, kLookDown = -0.2f;

const mech3::MechDfn& test_dfn() {
  static mech3::MechDfn dfn(0, nullptr);
  dfn.put<float>(0x174, kMaxYaw);
  dfn.put<float>(0x178, kMaxPitch);
  dfn.put<float>(0x17c, kMinPitch);
  return dfn;
}

bool g_zoomed_in = false;

// A player torso in mode 1 with the hooks its update reads, set back after.
struct PlayerTorso {
  mech3::Mech mech;
  mech3::MechControls controls;
  mech3::Torso torso;
  mech3::Leg legs[2];    // MechPart::update asks whether both feet are in water
  mech3::Foot feet[2];
  float local[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};  // node_changed writes the rotation here
  PlayerTorso() {
    controls.owner = &mech;
    mech.controls = &controls;
    mech.torso = &torso;
    for (int i = 0; i < 2; ++i) legs[i].foot = &feet[i], mech.legs[i] = &legs[i];
    torso.mech = &mech;
    torso.mode = 1;
    torso.rotation = local;
    torso.translation = reinterpret_cast<mech3::Vec3*>(local + 9);
    mech3::update_calls().dfn = [](mech3::Mech&) -> const mech3::MechDfn* { return &test_dfn(); };
    mech3::part_calls().look_limits = [](mech3::Mech&, float* yaw, float* up, float* down) {
      *yaw = kLookYaw, *up = kLookUp, *down = kLookDown;
    };
    // The reticule zoom (slow_turn): the player's HUD with bit 4 clear.
    mech3::world().player = &mech;
    mech3::heat_calls().screen = [](mech3::Mech&) -> void* { return &g_zoomed_in; };
    mech3::part_calls().screen_flags = [](void*) -> uint32_t { return g_zoomed_in ? 0u : 0x10u; };
  }
  ~PlayerTorso() {
    mech3::update_calls().dfn = nullptr;
    mech3::part_calls().look_limits = nullptr;
    mech3::part_calls().screen_flags = nullptr;
    mech3::heat_calls().screen = nullptr;
    mech3::world().player = nullptr;
  }
  mech3::LookState state() const {
    mech3::LookState s;
    s.controls_pitch = controls.pitch, s.controls_twist = controls.twist;
    s.controls_look_pitch = controls.axis_2c, s.controls_look_yaw = controls.axis_30;
    s.angles = {torso.yaw, torso.pitch, torso.look_yaw_angle, torso.look_pitch_angle};
    s.pitch_lock = torso.pitch_lock, s.slow = g_zoomed_in, s.absolute = torso.absolute;
    s.torso = {kMaxYaw, kMaxPitch, kMinPitch};
    s.look = {kLookYaw, kLookUp, kLookDown};
    return s;
  }
  // The step: PlayerControls::update's easing, animate_torso_hip, Torso::update.
  void step(const mech3::ControlTargets& t) {
    mech3::controls_ease(controls.pitch, t.pitch, kStep, t.straight.pitch);
    mech3::controls_ease(controls.twist, t.twist, kStep, t.straight.twist);
    mech3::controls_ease(controls.axis_2c, t.look_pitch, kStep, t.straight.look);
    mech3::controls_ease(controls.axis_30, t.look_yaw, kStep, t.straight.look);
    torso.set_twist(controls.twist, controls.axis_30);
    torso.set_pitch(controls.pitch, controls.axis_2c);
    torso.update(kStep);
  }
};

bool same_bits(float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; }

struct TorsoCase {
  const char* name;
  bool absolute, pitch_lock, zoomed_in;
  float yaw, pitch, look_yaw, look_pitch;
  mech3::ControlTargets targets;
};

}  // namespace

// The live view's next step is the step's own result, bit for bit: the rate
// and absolute modes, the pitch lock, the zoom's slow turn, and the clamps.
TEST(live_view_next_look_is_the_steps_own_result) {
  const TorsoCase cases[] = {
      {"rate, mouse twist", false, false, false, 0.1f, 0.0f, 0, 0, {0.0f, 2.4f, 0, 0}},
      {"rate, mouse pitch down", false, false, false, 0.0f, 0.2f, 0, 0, {-3.0f, 0.0f, 0, 0}},
      {"rate, twist key", false, false, false, -0.4f, 0.1f, 0, 0, {0.0f, -1.5f, 0, 0}},
      {"rate, against the yaw limit", false, false, false, 1.19f, 0.0f, 0, 0, {0.0f, 6.0f, 0, 0}},
      {"rate, against the pitch limits", false, false, false, 0.0f, 0.49f, 0, 0, {9.0f, 0.0f, 0, 0}},
      {"rate, free look", false, false, false, 0.2f, 0.0f, 0.3f, 0.1f, {0.0f, 0.0f, 2.0f, -4.0f}},
      {"rate, free look at its limit", false, false, false, 0.0f, 0.0f, 0.89f, 0.0f, {0, 0, 0.0f, 9.0f}},
      {"rate, zoomed in", false, false, true, 0.0f, 0.0f, 0, 0, {1.0f, 1.0f, 0, 0}},
      {"rate, pitch lock", false, true, false, 0.0f, 0.3f, 0.0f, 0.2f, {1.0f, 0.5f, 1.0f, 0.0f}},
      {"absolute, stick", true, false, false, 0.3f, -0.1f, 0, 0, {0.8f, -0.6f, 0.0f, 0.0f}},
      {"absolute, near the target", true, false, false, 0.95f, 0.0f, 0, 0, {0.0f, 0.8f, 0, 0}},
      // A mouse rate past 1 in the absolute mode: SMALL FIXES keeps the target in the limits.
      {"absolute, mouse rates past 1", true, false, false, 0.2f, 0.0f, 0.1f, 0.0f, {2.5f, -3.0f, 1.8f, -2.2f}},
      // PRECISE MOUSE: the mouse's inputs taken straight, a held key's eased.
      {"rate, precise mouse", false, false, false, 0.1f, 0.0f, 0.2f, 0.0f,
       {-1.2f, 2.4f, 0.6f, -0.9f, {true, true, true}}},
      {"rate, precise mouse with the twist key", false, false, false, 0.0f, 0.1f, 0, 0,
       {0.8f, 1.5f, 0, 0, {true, false, true}}},
  };
  for (const TorsoCase& c : cases) {
    PlayerTorso player;
    g_zoomed_in = c.zoomed_in;
    player.torso.absolute = c.absolute;
    player.torso.pitch_lock = c.pitch_lock;
    player.torso.yaw = c.yaw, player.torso.pitch = c.pitch;
    player.torso.look_yaw_angle = c.look_yaw, player.torso.look_pitch_angle = c.look_pitch;
    player.controls.twist = 0.3f, player.controls.pitch = -0.2f;
    player.controls.axis_30 = 0.1f, player.controls.axis_2c = 0.05f;
    // Two steps, so the second starts from what the first left.
    for (int n = 0; n < 2; ++n) {
      const mech3::LookStep predicted = mech3::next_look(player.state(), c.targets, kStep);
      player.step(c.targets);
      const mech3::Torso& t = player.torso;
      const bool same = same_bits(predicted.angles.yaw, t.yaw) && same_bits(predicted.angles.pitch, t.pitch) &&
                        same_bits(predicted.angles.look_yaw, t.look_yaw_angle) &&
                        same_bits(predicted.angles.look_pitch, t.look_pitch_angle) &&
                        same_bits(predicted.inputs.twist, t.twist_in) && same_bits(predicted.inputs.pitch, t.pitch_in) &&
                        same_bits(predicted.inputs.look_pitch, t.look_pitch);
      if (!same) std::printf("  case: %s, step %d\n", c.name, n + 1);
      EXPECT(same);
    }
  }
  g_zoomed_in = false;
}

// At alpha = 1 the live value is the next step's exactly, and at alpha = 0
// with no motion it is the newest step's: nothing jumps at a step.
TEST(live_view_split_ends_are_exact) {
  EXPECT(same_bits(mech3::live_angle(0.1f, 0.2f, 0.37f, 1.0f, true, -1.0f, 1.0f), 0.37f));
  EXPECT(same_bits(mech3::live_angle(0.1f, 0.2f, 0.2f, 0.0f, true, -1.0f, 1.0f), 0.1f));
  // Mouse motion at full weight from the first frame of a step.
  EXPECT(std::fabs(mech3::live_angle(0.1f, 0.1f, 0.4f, 0.0f, true, -1.0f, 1.0f) - 0.4f) < 1e-6f);
  // The rate mode's clamp, and none in the absolute mode.
  EXPECT(mech3::live_angle(0.9f, 1.0f, 1.0f, 0.5f, true, -1.0f, 1.0f) <= 1.0f);
  EXPECT(mech3::live_angle(0.0f, 0.0f, 1.5f, 0.5f, false, -1.0f, 1.0f) > 1.0f);
  const float newest[4] = {1, 0, 0, 0}, still[4] = {0.9950042f, 0, 0.0998334f, 0};
  const float moved[4] = {0.9800666f, 0, 0.1986693f, 0};
  float out[4];
  mech3::live_rotation(newest, still, moved, 1.0f, out);
  EXPECT(std::memcmp(out, moved, sizeof out) == 0);
  mech3::live_rotation(newest, still, still, 0.0f, out);
  bool newest_back = true;
  for (int i = 0; i < 4; ++i) newest_back = newest_back && std::fabs(out[i] - newest[i]) < 1e-6f;
  EXPECT(newest_back);
}

// A held twist key: the frames just before a step and just after it differ
// by about one frame's share of the step, not a step's jump.
TEST(live_view_a_held_twist_key_does_not_jump_at_the_step) {
  PlayerTorso player;
  const mech3::ControlTargets key{0.0f, 1.5f, 0.0f, 0.0f};
  for (int n = 0; n < 5; ++n) player.step(key);  // up to speed
  constexpr float kLastFrame = 0.9f;  // alpha of the last frame drawn before the step
  const mech3::LookState before = player.state();
  const mech3::LookStep next = mech3::next_look(before, key, kStep);
  const float last = mech3::live_angle(before.angles.yaw, next.angles.yaw, next.angles.yaw, kLastFrame, true,
                                       -kMaxYaw, kMaxYaw);
  player.step(key);
  const float first = player.torso.yaw;  // alpha 0 after the step: the newest step's value
  const float step_size = first - before.angles.yaw;
  EXPECT(step_size > 0.0f);
  EXPECT(std::fabs(first - last) <= (1.0f - kLastFrame) * step_size + 1e-6f);
}

TEST(live_view_mouse_peek_is_zero_without_the_mouse) {
  PendingMouse mouse;
  mouse.pending_x = 5;
  zin::state().mouse.x = 100;
  zin::state().mouse.fx = -0.6875f;
  zin::state().mouse_acquired = 0;
  zin::MouseInfo peek;
  zin::mouse_peek(&peek);
  EXPECT(peek.dx == 0 && peek.fdx == 0.0f);
  EXPECT(peek.x == 100 && peek.fx == -0.6875f);  // no motion: the position stays
  zin::state().mouse_acquired = 1;
  zin::state().mouse_open = false;
  zin::mouse_peek(&peek);
  EXPECT(peek.dx == 0 && peek.fdx == 0.0f);
  EXPECT(peek.x == 100 && peek.fx == -0.6875f);
}
