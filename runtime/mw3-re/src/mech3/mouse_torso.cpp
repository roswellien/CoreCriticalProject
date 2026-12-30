#include "mech3/mouse_torso.h"

#include <algorithm>
#include <cmath>

namespace mech3 {
namespace {
constexpr float kEase = 6.0f;       // the controls' easing, a second (0x005e25b4)
constexpr float kKeySnap = 0.05f;   // and its snap (0x005bd5f0)
constexpr float kTurnDone = 5e-4f;  // radians (0.03 degrees): the last of a stroke, turned at once
// Taking the gyro's part off the rate again rounds it; a real change of the rate is larger.
constexpr float kSameRate = 1e-3f;
constexpr float kSteepest = 1.2f;   // radians: keeps the tangents finite; past any reticle's place on the picture
}  // namespace

float MouseTorsoAxis::step(const MouseTorsoStep& s, float current) {
  const bool set_elsewhere = std::fabs(current - rate) > kSameRate;
  if (set_elsewhere) keyed = current, owed = 0.0f;

  const float ease = std::min(kEase * s.dt, 1.0f);
  keyed += (s.key_rate - keyed) * ease;
  if (std::fabs(s.key_rate - keyed) < kKeySnap) keyed = s.key_rate;

  owed = std::clamp(owed + s.motion, s.room_low, s.room_high);
  left_low = s.room_low - owed, left_high = s.room_high - owed;
  lead = owed * s.turn_scale + camera_behind;
  const bool finishes = s.motion == 0.0f && std::fabs(owed) < kTurnDone;
  const float turn = finishes ? owed : owed * ease;
  owed -= turn;

  camera_behind += turn * s.turn_scale;
  camera_step = camera_behind * s.camera_follow;
  camera_behind -= camera_step;
  rate = keyed + turn / s.dt;
  return rate;
}

void MouseTorsoAxis::rest(float current, float camera_follow) {
  keyed = rate = current;
  owed = left_low = left_high = 0.0f;
  lead = camera_behind;
  camera_step = camera_behind * camera_follow;
  camera_behind -= camera_step;
}

float MouseTorsoAxis::drawn_lead(float motion, float turn_scale, float alpha) const {
  return lead + std::clamp(motion, left_low, left_high) * turn_scale - camera_step * alpha;
}

void reticle_lead(float yaw, float pitch, const float zoom[2], float out[2]) {
  const float y = std::clamp(yaw, -kSteepest, kSteepest), p = std::clamp(pitch, -kSteepest, kSteepest);
  // A positive yaw is to the left and a positive pitch up; the picture's x runs right and its y down.
  out[0] = -std::tan(y) * zoom[0];
  out[1] = -std::tan(p) / std::cos(y) * zoom[1];
  const float length = std::hypot(out[0], out[1]);
  if (length > kMaxLead) out[0] *= kMaxLead / length, out[1] *= kMaxLead / length;
}

}  // namespace mech3
