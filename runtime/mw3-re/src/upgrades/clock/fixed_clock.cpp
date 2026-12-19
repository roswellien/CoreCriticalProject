#include "upgrades/clock/fixed_clock.h"

#include <algorithm>
#include <cassert>

#include "crt/msvc_rand.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/ztimer.h"
#include "upgrades/clock/blend.h"

namespace fclock {

namespace {
State g_state;
StepHook g_hook = nullptr;
StepHook g_end_hook = nullptr;
StartHook g_start_hook = nullptr;
}  // namespace

State& state() { return g_state; }
StepHook& step_hook() { return g_hook; }
StepHook& step_end_hook() { return g_end_hook; }
StartHook& start_hook() { return g_start_hook; }

bool on() { return zfix::fixed_clock_on(); }

void start(bool fresh) {
  State& s = g_state;
  s.owed = 0;
  if (fresh) s.steps = 0, blend_forget();
  if (fresh && g_start_hook) g_start_hook();
  s.total = ztimer::state().total_scaled;
}

int begin_frame() {
  State& s = g_state;
  ztimer::State& t = ztimer::state();
  s.frame = true;
  s.draw_dt = t.dt;
  s.draw_raw = t.raw_dt;
  // The pass's time, capped as ztimer caps a frame (0.125 s): a stall slows the game rather than piling up steps.
  uint64_t ns = t.raw_ns;
  if (t.clamp_enabled != 0) ns = std::min<uint64_t>(ns, static_cast<uint64_t>(static_cast<double>(t.max_dt) * 1e9));
  s.owed += ns * 30u;
  const uint64_t n = s.owed / kStepUnits;
  s.owed -= n * kStepUnits;
  t.total_scaled = t.total_raw = s.total;
  return static_cast<int>(n);
}

void begin_step() {
  assert(!blend_applied());  // no step reads a drawn matrix (BT-49)
  State& s = g_state;
  ztimer::State& t = ztimer::state();
  t.dt = t.raw_dt = kStep;
  s.total = s.total + kStep;
  t.total_scaled = t.total_raw = s.total;
  if (g_hook) g_hook(s.steps + 1);
}

void end_step() {
  ++g_state.steps;
  ++zcls::frames().frame;
  blend_snapshot();
  if (g_end_hook) g_end_hook(g_state.steps);
}

void begin_draw() {
  State& s = g_state;
  ztimer::State& t = ztimer::state();
  t.dt = s.draw_dt;
  t.raw_dt = s.draw_raw;
  s.drawing = true;
  crt::rand_draw_stream() = true;
}

void end_frame() {
  State& s = g_state;
  s.drawing = false;
  s.frame = false;
  crt::rand_draw_stream() = false;
}

float alpha() { return static_cast<float>(static_cast<double>(g_state.owed) / static_cast<double>(kStepUnits)); }

float draw_alpha() {
  const State& s = g_state;
  if (!s.blend) return -1.0f;
  return s.blend_at >= 0.0f ? std::min(s.blend_at, 1.0f) : alpha();
}

}  // namespace fclock
