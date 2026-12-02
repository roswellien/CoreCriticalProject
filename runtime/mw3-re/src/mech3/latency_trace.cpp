#include "mech3/latency_trace.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "mech3/live_view.h"

namespace mech3 {

namespace {

constexpr int kFlushEvery = 256;
constexpr int kFallenBack = 12, kFallenFront = 13;  // anim_state (mech_update.cpp)
// A recoil or hit counts when it grew by more than float noise.
constexpr float kGrowth = 1e-6f;

std::FILE* g_file = nullptr;
int g_unflushed = 0;
std::chrono::steady_clock::time_point g_start;
// Steps run since the last frame record: the frame's "steps".
int g_steps_since_frame = 0;
LiveStep g_last_step;
// The last frame drawn since the previous step, for that step's shown_gap and
// prediction_miss.
bool g_have_frame = false;
LiveFrame g_last_frame;

// A number, or null for one that has none (NaN or infinite).
void put_number(const char* name, double value, bool comma = true) {
  if (std::isfinite(value)) std::fprintf(g_file, "\"%s\":%.9g", name, value);
  else std::fprintf(g_file, "\"%s\":null", name);
  if (comma) std::fputc(',', g_file);
}

double nothing() { return std::nan(""); }

void end_record() {
  std::fputs("}\n", g_file);
  if (++g_unflushed >= kFlushEvery) latency_trace_flush();
}

double real_seconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
}

void put_event(uint32_t step, const char* kind) {
  std::fprintf(g_file, "{\"type\":\"event\",\"step\":%u,\"kind\":\"%s\"", step, kind);
  end_record();
}

}  // namespace

bool latency_trace_open(const std::string& path) {
  g_file = std::fopen(path.c_str(), "wb");
  if (!g_file) return false;
  g_start = std::chrono::steady_clock::now();
  std::atexit([] {
    if (!g_file) return;
    latency_trace_flush();
    std::fclose(g_file);
    g_file = nullptr;
  });
  live_view_set_measuring(true);
  return true;
}

bool latency_trace_on() { return g_file != nullptr; }

void latency_trace_flush() {
  if (!g_file) return;
  std::fflush(g_file);
  g_unflushed = 0;
}

void latency_trace_step(uint32_t step, const LiveStep& s) {
  if (!g_file) return;
  ++g_steps_since_frame;
  const bool frame_ran = g_have_frame && !g_last_frame.skip && s.valid;
  std::fprintf(g_file, "{\"type\":\"step\",\"step\":%u,", step);
  put_number("yaw", s.valid ? s.yaw : nothing());
  put_number("pitch", s.valid ? s.pitch : nothing());
  put_number("camera_yaw", s.valid ? s.camera_yaw : nothing());
  put_number("camera_pitch", s.valid ? s.camera_pitch : nothing());
  put_number("shown_gap_yaw", frame_ran ? g_last_frame.live_yaw - s.yaw : nothing());
  put_number("shown_gap_pitch", frame_ran ? g_last_frame.live_pitch - s.pitch : nothing());
  // The camera's only when the last frame drew it live (the cockpit).
  const bool camera_ran = frame_ran && g_last_frame.camera_live;
  put_number("shown_gap_camera_yaw", camera_ran ? g_last_frame.live_camera_yaw - s.camera_yaw : nothing());
  put_number("shown_gap_camera_pitch", camera_ran ? g_last_frame.live_camera_pitch - s.camera_pitch : nothing());
  put_number("prediction_miss_yaw", frame_ran ? g_last_frame.predicted_yaw - s.yaw : nothing());
  put_number("prediction_miss_pitch", frame_ran ? g_last_frame.predicted_pitch - s.pitch : nothing());
  put_number("prediction_miss_camera_yaw", camera_ran ? g_last_frame.predicted_camera_yaw - s.camera_yaw : nothing());
  put_number("prediction_miss_camera_pitch", camera_ran ? g_last_frame.predicted_camera_pitch - s.camera_pitch : nothing(),
             false);
  end_record();
  // Only the first step after a frame has that frame before it.
  g_have_frame = false;
  if (s.valid && g_last_step.valid) {
    const LiveStep& before = g_last_step;
    if (s.jolt_spin > before.jolt_spin + kGrowth) put_event(step, "hit");
    if (std::fabs(s.kick) > std::fabs(before.kick) + kGrowth ||
        std::fabs(s.kick_twist) > std::fabs(before.kick_twist) + kGrowth)
      put_event(step, "recoil");
    if (s.blocked || std::fabs(s.yaw_rate) > std::fabs(before.yaw_rate) + kGrowth) put_event(step, "collision");
    const bool fallen = s.anim_state == kFallenBack || s.anim_state == kFallenFront;
    const bool was_fallen = before.anim_state == kFallenBack || before.anim_state == kFallenFront;
    if (fallen && !was_fallen) put_event(step, "fall");
    if (s.view != before.view || s.camera_mode != before.camera_mode) put_event(step, "view");
    if (s.at_limit) put_event(step, "clamp");
  }
  g_last_step = s;
}

void latency_trace_frame(const LiveFrame& f, float frame_seconds) {
  if (!g_file) return;
  const bool ran = !f.skip;
  std::fputs("{\"type\":\"frame\",", g_file);
  put_number("time", real_seconds());
  put_number("frame_time", frame_seconds);
  std::fprintf(g_file, "\"steps\":%d,", g_steps_since_frame);
  put_number("alpha", f.alpha);
  std::fprintf(g_file, "\"dx\":%d,\"dy\":%d,", static_cast<int>(f.mouse_dx), static_cast<int>(f.mouse_dy));
  put_number("live_yaw", ran ? f.live_yaw : nothing());
  put_number("live_pitch", ran ? f.live_pitch : nothing());
  put_number("blended_yaw", f.blended_yaw);
  put_number("blended_pitch", f.blended_pitch);
  put_number("live_camera_yaw", ran ? f.live_camera_yaw : nothing());
  put_number("live_camera_pitch", ran ? f.live_camera_pitch : nothing());
  put_number("blended_camera_yaw", f.blended_camera_yaw);
  put_number("blended_camera_pitch", f.blended_camera_pitch);
  std::fprintf(g_file, "\"camera_live\":%s,", ran && f.camera_live ? "true" : "false");
  const bool reticle = ran && f.reticle;
  put_number("live_reticle_x", reticle ? f.live_reticle_x : nothing());
  put_number("live_reticle_y", reticle ? f.live_reticle_y : nothing());
  put_number("step_reticle_x", reticle ? f.step_reticle_x : nothing());
  put_number("step_reticle_y", reticle ? f.step_reticle_y : nothing());
  if (f.skip) std::fprintf(g_file, "\"skip\":\"%s\"", f.skip);
  else std::fputs("\"skip\":null", g_file);
  end_record();
  g_steps_since_frame = 0;
  g_have_frame = true;
  g_last_frame = f;
}

}  // namespace mech3
