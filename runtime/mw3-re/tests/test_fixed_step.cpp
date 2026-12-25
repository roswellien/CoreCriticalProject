#include <algorithm>
#include <cstdint>
#include <cstring>
#include <random>

#include "check.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zrender/zrndr_fog.h"
#include "gamez/zrender/zrndr_tint.h"
#include "gamez/ztwod/twod_weather.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/fixed_step.h"
#include "platform/platform.h"

// #485 (docs/fixed-step.md): the mission simulation runs whole 1/30 s steps,
// so the same stretch of time gives the same steps however it is cut up.

namespace {
// Steps run for `seconds` of frames `frame_seconds` long.
int steps_over(double seconds, double frame_seconds) {
  mech3::FixedStep step;
  int total = 0;
  const int frames = static_cast<int>(seconds / frame_seconds + 0.5);
  for (int i = 0; i < frames; ++i) total += step.feed(frame_seconds);
  return total;
}
}  // namespace

TEST(fixed_step_runs_the_same_steps_at_30_60_144_and_240_hz) {
  EXPECT(steps_over(10.0, 1.0 / 30.0) == 300);
  EXPECT(steps_over(10.0, 1.0 / 60.0) == 300);
  EXPECT(steps_over(10.0, 1.0 / 240.0) == 300);
  // 1440 frames of 1/144 s are exactly 10 s.
  EXPECT(steps_over(10.0, 1.0 / 144.0) == 300);
}

TEST(fixed_step_caps_a_long_frame_at_four_steps) {
  mech3::FixedStep step;
  EXPECT(step.feed(1.0) == 3);  // 0.125 s counted: three whole steps, a part left
  EXPECT(step.feed(0.0) == 0);
  mech3::FixedStep fresh;
  EXPECT(fresh.feed(0.03) == 0);
  EXPECT(fresh.feed(5.0) == 4);  // 0.03 + 0.125 s: four steps at most from one frame's cap
}

TEST(fixed_step_alpha_and_reset) {
  mech3::FixedStep step;
  EXPECT(step.feed(1.0 / 60.0) == 0);
  EXPECT(step.alpha() > 0.49f && step.alpha() < 0.51f);
  EXPECT(step.feed(1.0 / 60.0) == 1);
  EXPECT(step.alpha() < 0.01f);
  step.feed(0.02);
  step.reset();
  EXPECT(step.alpha() == 0.0f);
  EXPECT(step.feed(0.0) == 0);
}

TEST(fixed_step_negative_frame_time_counts_as_none) {
  mech3::FixedStep step;
  EXPECT(step.feed(-1.0) == 0);
  EXPECT(step.alpha() == 0.0f);
}

namespace {
// The accumulator of 207f15029, the gameplay reference (#1164). A frozen copy:
// do not update it with FixedStep, or the test below compares it with itself.
struct ReferenceStep {
  double pending = 0;
  int feed(double frame_seconds) {
    pending += std::clamp(frame_seconds, 0.0, 0.125);
    int steps = 0;
    while (pending >= 1.0 / 30.0 - 1e-9) {
      pending = std::max(0.0, pending - 1.0 / 30.0);
      ++steps;
    }
    return steps;
  }
  float alpha() const {
    return static_cast<float>(std::clamp(pending / (1.0 / 30.0), 0.0, 1.0));
  }
};

uint32_t float_bits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

// Milliseconds and nanoseconds of one clock, as SDL gives them.
struct NanosecondClock : platform::Clock {
  uint64_t now_ns = 0;
  uint32_t ticks_ms() override { return static_cast<uint32_t>(now_ns / 1000000u); }
  uint64_t ticks_ns() override { return now_ns; }
};
}  // namespace

// Which drawn frame each step runs on decides which frame's input it samples,
// so counts must match on every frame, not only in total.
TEST(fixed_step_matches_the_reference_on_every_frame) {
  const ztimer::State saved_timer = ztimer::state();
  std::mt19937 random(1164);
  int count_differences = 0;
  int alpha_differences = 0;
  int steps_run = 0;
  for (int run = 0; run < 100; ++run) {
    ztimer::state() = ztimer::State{};
    NanosecondClock clock;
    clock.now_ns = 1000000000u + random() % 1000000u;  // any phase within a millisecond
    ztimer::set_clock(&clock);
    ztimer::init();
    mech3::FixedStep step;
    ReferenceStep reference;
    for (int frame = 0; frame < 1000; ++frame) {
      const bool hitch = random() % 200 == 0;
      clock.now_ns += hitch ? 200000000u : 2000000u + random() % 40000000u;
      if (random() % 300 == 0) ztimer::state().scale = 0.5f;
      if (random() % 400 == 0) {
        step.reset();
        reference = ReferenceStep{};
      }
      ztimer::update();
      const int expected = reference.feed(ztimer::state().dt);
      steps_run += expected;
      if (step.feed(ztimer::state().dt) != expected) ++count_differences;
      if (float_bits(step.alpha()) != float_bits(reference.alpha())) ++alpha_differences;
    }
    ztimer::set_clock(nullptr);
  }
  ztimer::state() = saved_timer;
  EXPECT(steps_run > 50000);
  EXPECT(count_differences == 0);
  EXPECT(alpha_differences == 0);
}

// A drawn frame's code reads the buttons as one poll for the frame would leave
// them (zin::DrawnFrameInput): a press from an earlier of two polls is still a
// press, a frame with no poll sees a press once (then held) and a release once
// (then up), and after the frame the polls' own states come back.
TEST(fixed_step_drawn_frame_input_is_one_poll_a_frame) {
  constexpr int kKey = 0x1c;  // Enter
  zin::reset_state();
  zin::State& s = zin::state();
  // Two polls in the frame: pressed at the first, held at the second.
  zin::frame_input_begin();
  s.keys[kKey].state = zin::kPressed, s.mouse.left = zin::kPressed;
  zin::poll(false);
  s.keys[kKey].state = zin::kHeld, s.mouse.left = zin::kHeld;
  zin::poll(false);
  {
    zin::DrawnFrameInput view;
    EXPECT((zin::key_state(kKey) & zin::kPressed) != 0);
    EXPECT((s.mouse.left & zin::kPressed) != 0);
  }
  EXPECT(s.keys[kKey].state == zin::kHeld && s.mouse.left == zin::kHeld);
  // A frame with no poll after a press: held, not pressed again.
  zin::frame_input_begin();
  s.keys[kKey].state = zin::kPressed;
  {
    zin::DrawnFrameInput view;
    EXPECT(zin::key_state(kKey) == zin::kHeld);
  }
  EXPECT(s.keys[kKey].state == zin::kPressed);
  // One poll with a tap (pressed and let go): read as polled.
  zin::frame_input_begin();
  s.keys[kKey].state = zin::kPressed | zin::kReleased;
  zin::poll(false);
  {
    zin::DrawnFrameInput view;
    EXPECT(zin::key_state(kKey) == (zin::kPressed | zin::kReleased));
  }
  // A frame with no poll after a release: up.
  zin::frame_input_begin();
  {
    zin::DrawnFrameInput view;
    EXPECT(zin::key_state(kKey) == 0);
  }
  zin::reset_state();
}

namespace {
int g_tint_quads = 0;
void count_tint_quad(uint16_t, const int32_t*, double) { ++g_tint_quads; }

// How many of `frames` drawn frames draw the screen tint, the weather layer
// updated once a frame as in the mission's drawing paths.
int tint_frames_drawn(int frames) {
  g_tint_quads = 0;
  for (int i = 0; i < frames; ++i) ztwod::weather_tick(1.0f / 144.0f);
  return g_tint_quads;
}
}  // namespace

// #950: the animations' screen tint (event 36: a missile rack firing near the
// player, a missile hit) is set once a step, and the original hides it after
// one update of the weather layer. With five frames drawn per step at 144 Hz
// only the first showed it, a 30 Hz full-screen strobe. Held until the next
// step, every frame between two steps draws it; not held, it is the original's
// one update.
TEST(fixed_step_screen_tint_shows_on_every_frame_until_the_next_step) {
  int& device = zrndr::device_fog().active;
  const int saved_device = device;
  auto& quad = zrndr::tint_hooks().quad;
  const auto saved_quad = quad;
  device = 1;  // the Direct3D path: the tint goes to the quad hook
  quad = count_tint_quad;
  ztwod::WeatherLayer& layer = ztwod::weather_layer();
  const ztwod::Rect* saved_rect0 = layer.rects[0];
  const ztwod::Rect* saved_rect1 = layer.rects[1];
  const ztwod::Rect* saved_tint_rect = layer.tint.rect;
  ztwod::Rect screen{};
  screen.right = 640, screen.bottom = 480;
  ztwod::weather_rect(0, &screen);
  ztwod::weather_rect(1, nullptr);

  ztwod::weather_hold_tint_until_step(true);
  ztwod::weather_tint_step_begin();
  ztwod::weather_tint(0x7fff, 0.85);
  EXPECT(tint_frames_drawn(5) == 5);
  // The next step's start hides it; a step whose animation still flashes
  // shows it again.
  ztwod::weather_tint_step_begin();
  EXPECT(tint_frames_drawn(5) == 0);
  ztwod::weather_tint(0x7fff, 0.5);
  EXPECT(tint_frames_drawn(5) == 5);
  // Photo mode's frozen frames leave the held flash out.
  g_tint_quads = 0;
  ztwod::weather_draw_photo();
  EXPECT(g_tint_quads == 0);
  // Leaving held mode hides a held tint rather than leaving it on for good.
  ztwod::weather_hold_tint_until_step(false);
  EXPECT(tint_frames_drawn(1) == 0);

  // Not held: one update draws it, then it hides, as in the original.
  ztwod::weather_tint(0x7fff, 0.85);
  EXPECT(tint_frames_drawn(5) == 1);
  // A tint first shown not held keeps no timer once shown held.
  ztwod::weather_tint(0x7fff, 0.85);
  ztwod::weather_hold_tint_until_step(true);
  ztwod::weather_tint(0x7fff, 0.85);
  EXPECT(tint_frames_drawn(3) == 3);

  ztwod::weather_hold_tint_until_step(false);
  // The layer's rects and the tint's copy of the first point at `screen`,
  // which ends with this test.
  ztwod::weather_rect(0, saved_rect0);
  ztwod::weather_rect(1, saved_rect1);
  layer.tint.rect = saved_tint_rect;
  quad = saved_quad;
  device = saved_device;
}

TEST(fixed_step_admission_across_hitch_and_reset) {
  mech3::FixedStep step;
  EXPECT(step.feed(1.0 / 60.0) == 0);
  EXPECT(step.feed(1.0 / 60.0) == 1);
  EXPECT(step.feed(0.03) == 0);
  // A long hitch is capped rather than replayed in full.
  EXPECT(step.feed(5.0) == 4);

  step.reset();
  EXPECT(step.alpha() == 0.0f);
  EXPECT(step.feed(1.0 / 30.0) == 1);

  // Fresh clocks on either side of the admission tolerance just below one step.
  mech3::FixedStep outside_tolerance;
  EXPECT(outside_tolerance.feed(mech3::FixedStep::kStepSeconds - 2e-9) == 0);
  mech3::FixedStep inside_tolerance;
  EXPECT(inside_tolerance.feed(mech3::FixedStep::kStepSeconds - 0.5e-9) == 1);
}
