#pragma once
#include <cstdint>

// Ours (BT-47, docs/fixed-clock.md): a mission's logic in steps of exactly 1/30 s, the exe's 30 fps frame, however
// fast it is drawn. The Core frame (mech3/app_states.cpp) runs the steps owed, then draws once. Only the frame time,
// the counters and the random sequence the steps and the drawing see live here; no game code.
namespace fclock {

constexpr float kStep = 1.0f / 30.0f;
constexpr uint64_t kStepUnits = 1000000000u;  // what is owed is counted in nanoseconds x 30: one step exactly

struct State {
  uint64_t owed = 0;      // nanoseconds x 30 not yet stepped
  uint64_t steps = 0;     // steps run since the clock started
  float total = 0;        // the step clock: ztimer's totals while it runs
  float draw_dt = 0;      // this pass's frame time, for the drawing
  float draw_raw = 0;
  bool frame = false;     // a Core frame is running stepped: the flip leaves the step counter alone
  bool drawing = false;   // its drawing
  // Ours (BT-49): the drawing between the steps (blend.h): `blend` off draws the steps as they are; `blend_at` in
  // 0..1 draws every frame at that point between them (--blend-at, the shots), else where the clock is.
  bool blend = true;
  float blend_at = -1.0f;
  bool preview = true;    // ours (BT-50): the aim preview (--no-aim-preview)
  uint64_t previewed = 0; // drawings it turned the aim in
};
State& state();

bool on();             // the switch (zfix fixed_clock), never on the probes' path
void start(bool fresh);  // a mission entered or returned to: nothing owed, the step clock from ztimer's totals;
                         // `fresh` (its start) counts the steps from 0
int begin_frame();     // the steps due this pass (at most 4: ztimer's longest frame, 0.125 s)
void begin_step();     // ztimer's frame time and totals the step's
void end_step();       // the step counted ([0x0072f338] counts steps)
void begin_draw();     // ztimer's frame time the pass's, the random numbers the drawing's own
void end_frame();
float alpha();         // how far the clock is into the next step, 0..1
float draw_alpha();    // where the drawing falls between the last two steps (blend.h), -1 for none

// For the tests (the same-state run): called at the start of each step with its number, from 1.
using StepHook = void (*)(uint64_t step);
StepHook& step_hook();
StepHook& step_end_hook();  // at the end of each step, with its number
// For the comparisons (--pin-start): at a mission's start, before the step clock reads ztimer's total, with the clock
// on or off (docs/fixed-clock.md, What a mission starts from).
using StartHook = void (*)();
StartHook& start_hook();

}  // namespace fclock
