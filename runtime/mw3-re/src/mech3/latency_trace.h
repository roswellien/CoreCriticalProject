#pragma once
#include <cstdint>
#include <string>

// Ours (#751 stage 1, experimental, not merged): mw3 --latency-trace FILE.
// JSON Lines, one record per line, flushed every 256 records and at the end:
//   {"type":"frame", ...}  each frame drawn between steps: the real time, the
//       frame's time, the steps it ran, alpha, the unread mouse motion, the
//       live and blended torso and camera angles, and why the live view stood
//       aside ("skip", null when it ran);
//   {"type":"step", ...}   each step: its number, the torso's and camera's
//       angles after it, and two differences from the last frame drawn before
//       it: shown_gap (that frame's live value minus the step's result, what
//       the eye sees change at the step) and prediction_miss (that frame's
//       value at alpha = 1, minus the result: what the live view got wrong);
//   {"type":"event", ...}  what the step saw, worked out by comparing it with
//       the step before: hit, recoil, collision, fall, view, clamp.
// Angles are radians. A value that has no meaning on a record is null. It
// measures with --cc-live-view on or off. Keep trace files outside the checkout.
namespace mech3 {

struct LiveFrame;
struct LiveStep;

bool latency_trace_open(const std::string& path);  // false: the file could not be made
bool latency_trace_on();
// After each step's live_view_after_step; `step` its number (zcls::frames().step).
void latency_trace_step(uint32_t step, const LiveStep& s);
// After each live_view_before_draw; `frame_seconds` the frame's own time.
void latency_trace_frame(const LiveFrame& f, float frame_seconds);
void latency_trace_flush();

}  // namespace mech3
