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
}  // namespace

float MouseTorsoAxis::step(const MouseTorsoStep& s, float current) {
  const bool set_elsewhere = std::fabs(current - rate) > kSameRate;
  if (set_elsewhere) keyed = current, owed = 0.0f;

  const float ease = std::min(kEase * s.dt, 1.0f);
  keyed += (s.key_rate - keyed) * ease;
  if (std::fabs(s.key_rate - keyed) < kKeySnap) keyed = s.key_rate;

  owed = std::clamp(owed + s.motion, s.room_low, s.room_high);
  const bool finishes = s.motion == 0.0f && std::fabs(owed) < kTurnDone;
  const float turn = finishes ? owed : owed * ease;
  owed -= turn;

  // Handed over larger while zoomed: the zoom slows what the hand asks for, not a turn it already asked for.
  rate = keyed + turn / (s.dt * s.turn_scale);
  return rate;
}

void MouseTorsoAxis::rest(float current) {
  keyed = rate = current;
  owed = 0.0f;
}

}  // namespace mech3
