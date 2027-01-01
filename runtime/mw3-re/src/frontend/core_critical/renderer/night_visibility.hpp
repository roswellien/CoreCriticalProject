#pragma once
// Night Visibility (#1283): an accessibility option that brightens the finished
// 3D world for players who struggle with dark scenes. It runs before the HUD is
// drawn, so text and gauges keep their own brightness.
#include <stdexcept>
#include <string>
#include <string_view>

namespace mw34::night_visibility {

// How much brighter the darkest pixels become; 1 is off and draws no pass.
inline float shadow_gain(std::string_view level) {
  if (level == "off") return 1.f;
  if (level == "low") return 1.6f;
  if (level == "medium") return 2.4f;
  if (level == "high") return 3.6f;
  throw std::invalid_argument("Unknown night visibility level: " + std::string(level));
}

// The curve in night_visibility.frag, for the checks. It multiplies near-black
// by `gain` and leaves 0 and 1 where they are, so highlights never clip.
inline float brighten(float value, float gain) {
  return value * gain / (1.f + (gain - 1.f) * value);
}

}  // namespace mw34::night_visibility
