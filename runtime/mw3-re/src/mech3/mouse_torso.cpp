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
constexpr float kLeastDepth = 0.1f;  // a hand beside or behind the camera still gives a direction on the picture
}  // namespace

float MouseTorsoAxis::step(const MouseTorsoStep& s, float current) {
  const bool set_elsewhere = std::fabs(current - rate) > kSameRate;
  if (set_elsewhere) keyed = current, owed = 0.0f;

  const float ease = std::min(kEase * s.dt, 1.0f);
  keyed += (s.key_rate - keyed) * ease;
  if (std::fabs(s.key_rate - keyed) < kKeySnap) keyed = s.key_rate;

  owed = std::clamp(owed + s.motion, s.room_low, s.room_high);
  left_low = s.room_low - owed, left_high = s.room_high - owed;
  hand_ahead = owed;
  lead = owed + camera_behind;
  const bool finishes = s.motion == 0.0f && std::fabs(owed) < kTurnDone;
  const float turn = finishes ? owed : owed * ease;
  owed -= turn;

  // Handed over larger while zoomed: the zoom slows what the hand asks for, not a turn it already asked for.
  const float mouse_rate = turn / (s.dt * s.turn_scale);
  camera_behind += turn;
  camera_step = (camera_behind + mouse_rate * s.camera_bob) * s.camera_follow;
  camera_behind -= camera_step;
  rate = keyed + mouse_rate;
  return rate;
}

void MouseTorsoAxis::rest(float current, float camera_follow) {
  keyed = rate = current;
  owed = hand_ahead = left_low = left_high = 0.0f;
  lead = camera_behind;
  camera_step = camera_behind * camera_follow;
  camera_behind -= camera_step;
}

float MouseTorsoAxis::motion_taken(float motion) const { return std::clamp(motion, left_low, left_high); }

float MouseTorsoAxis::drawn_lead(float motion, float alpha) const {
  return lead + motion_taken(motion) - camera_step * alpha;
}

void reticle_place(const ReticleLead& lead, float out[2]) {
  const float hand_sin = std::sin(lead.hand_pitch), hand_cos = std::cos(lead.hand_pitch);
  const float yaw_sin = std::sin(lead.yaw), yaw_cos = std::cos(lead.yaw);
  // The line the reticle shows once the camera looks where the hand points: that way, off to the pointer's place.
  const float across = lead.pointer[0] / lead.zoom[0], up = -lead.pointer[1] / lead.zoom[1];
  // The same line in the mech's axes: x right, y up, ahead forward, with the camera's yaw as straight ahead.
  const float level = hand_cos - up * hand_sin;  // how far it goes along the hand's yaw
  const float x = across * yaw_cos - level * yaw_sin;
  const float y = hand_sin + up * hand_cos;
  const float ahead = level * yaw_cos + across * yaw_sin;
  // Seen by the camera, pitched as it is.
  const float camera_pitch = lead.hand_pitch - lead.pitch;
  const float camera_sin = std::sin(camera_pitch), camera_cos = std::cos(camera_pitch);
  const float depth = std::max(ahead * camera_cos + y * camera_sin, kLeastDepth);
  const float seen_up = y * camera_cos - ahead * camera_sin;
  const float seen[2] = {x / depth * lead.zoom[0], -seen_up / depth * lead.zoom[1]};
  const float from_pointer[2] = {seen[0] - lead.pointer[0], seen[1] - lead.pointer[1]};
  const float length = std::hypot(from_pointer[0], from_pointer[1]);
  const float kept = length > kMaxLead ? kMaxLead / length : 1.0f;
  for (int i = 0; i < 2; ++i) out[i] = std::clamp(lead.pointer[i] + from_pointer[i] * kept, -1.0f, 1.0f);
}

}  // namespace mech3
