#pragma once

#include "frontend/core_critical/renderer/campaign_lighting.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// Ours (#1019): mission-owned visual state, published before the renderer notification.
// A value owns all its data; its id is deliberately unrelated to the inherited stock mission.
namespace platform {
inline std::optional<mw34::campaign::MissionEnvironment>& map_lighting() {
  static std::optional<mw34::campaign::MissionEnvironment> environment;
  return environment;
}

// One MW34ENV1 entry, little endian and independent of native structure padding.
// A malformed entry never publishes a partially decoded profile.
inline mw34::campaign::MissionEnvironment
decode_map_lighting(const std::vector<uint8_t>& bytes) {
  if (bytes.size() < 12 || bytes.size() > 4096 ||
      std::memcmp(bytes.data(), "MW34ENV1", 8) != 0)
    throw std::runtime_error("invalid map lighting size or signature");
  size_t cursor = 8;
  const auto integer = [&]() {
    if (bytes.size() - cursor < 4)
      throw std::runtime_error("truncated map lighting value");
    uint32_t value = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
      value |= static_cast<uint32_t>(bytes[cursor++]) << shift;
    return value;
  };
  const auto number = [&](float low, float high) {
    const uint32_t bits = integer();
    float value;
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(value));
    if (!std::isfinite(value) || value < low || value > high)
      throw std::runtime_error("invalid map lighting number");
    return value;
  };
  const auto flag = [&]() {
    const uint32_t value = integer();
    if (value > 1)
      throw std::runtime_error("invalid map lighting flag");
    return value != 0;
  };
  if (integer() != 1)
    throw std::runtime_error("map lighting must contain exactly one profile");
  const uint32_t length = integer();
  if (length < 1 || length > 16 || length > bytes.size() - cursor)
    throw std::runtime_error("invalid map lighting identity");
  for (uint32_t index = 0; index < length; ++index) {
    const auto character = bytes[cursor++];
    if (!((character >= 'a' && character <= 'z') ||
          (character >= '0' && character <= '9') || character == '_' || character == '-'))
      throw std::runtime_error("invalid map lighting identity");
  }
  mw34::campaign::MissionEnvironment environment;
  environment.id = "map";
  environment.azimuth = number(-360.f, 360.f);
  environment.elevation = number(0.f, 90.f);
  for (auto& component : environment.sun_color) component = number(0.f, 4.f);
  environment.sun_strength = number(0.f, 4.f);
  for (auto& component : environment.ambient_color) component = number(0.f, 4.f);
  environment.ambient_strength = number(0.f, 2.f);
  environment.night_world_gain = number(0.f, 1.f);
  for (auto& component : environment.sky_tint) component = number(0.f, 4.f);
  environment.sky_brightness = number(0.f, 4.f);
  for (auto& component : environment.sky_glow_color) component = number(0.f, 4.f);
  environment.sky_glow_strength = number(0.f, 4.f);
  environment.sky_glow_focus = number(0.f, 20.f);
  for (auto& component : environment.sky_grade) component = number(0.f, 1.f);
  environment.horizon_low = number(0.f, .9f);
  environment.horizon_high = number(0.f, 1.f);
  for (auto& component : environment.haze_color) component = number(0.f, 1.f);
  for (auto& component : environment.haze_scale) component = number(0.f, 4.f);
  environment.fog_distance = number(0.f, 10000.f);
  environment.shadows = flag();
  environment.shadow_range = number(0.f, 10000.f);
  environment.shadow_bias = number(0.f, 10.f);
  environment.shadow_darkness = number(0.f, 1.f);
  environment.rain_intensity = number(0.f, 1.f);
  environment.wet_reflection = number(0.f, 1.f);
  environment.has_lightning = flag();
  environment.valley_fog_altitude = number(-10000.f, 10000.f);
  environment.valley_fog_density = number(0.f, 4.f);
  environment.dust_intensity = number(0.f, 1.f);
  environment.smog_intensity = number(0.f, 1.f);
  environment.heat_shimmer = number(0.f, 1.f);
  environment.volcanic_ash = number(0.f, 1.f);
  environment.lava_glow = number(0.f, 1.f);
  environment.is_interior = flag();
  if (environment.horizon_low >= environment.horizon_high &&
      !(environment.is_interior && environment.horizon_low == 0.f &&
        environment.horizon_high == 0.f))
    throw std::runtime_error("invalid map lighting horizon");
  const uint32_t lights = integer();
  if (lights > 64 || bytes.size() - cursor != static_cast<size_t>(lights) * 48)
    throw std::runtime_error("invalid map lighting emitter count or size");
  environment.env_lights.resize(lights);
  for (auto& light : environment.env_lights) {
    for (auto& component : light.start) component = number(-1000000.f, 1000000.f);
    if (light.start[3] < 0.f || light.start[3] > 10000.f)
      throw std::runtime_error("invalid map lighting emitter radius");
    for (auto& component : light.end) component = number(-1000000.f, 1000000.f);
    for (auto& component : light.color) component = number(0.f, 64.f);
  }
  return environment;
}
}  // namespace platform
