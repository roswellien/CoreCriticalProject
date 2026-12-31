#pragma once
#include "campaign_lighting.hpp"
#include "platform/prepared_visuals.h"
#include "sun_lighting.hpp"
#include <string>
namespace mw34::campaign {
inline std::string canonical_mission_id(int world, int number) {
  static constexpr const char *worlds[] = {"c1", "c2", "c3", "c4", "c4", "t1"};
  static constexpr int first[] = {1, 1, 1, 1, 4, 1},
                       last[] = {4, 4, 6, 3, 6, 4};
  if (world < 0 || world >= 6 || number < first[world] || number > last[world])
    return {};
  return std::string(worlds[world]) + "m" + std::to_string(number);
}
// The campaign mission whose profile is the game's daytime look. An AI arena
// match's "day" (kTimesOfDay in mech3/arena_setup.h) borrows the same one.
inline constexpr std::string_view daytime_lighting_mission = "c3m1";
// The mission whose lighting profile to use for the loaded mission. An arena
// match's own time of day wins over the player's Daytime Lighting (#1287).
// Sealed interiors keep their own profile (see apply_daytime_interior), and maps
// without a profile have nothing to replace.
inline std::string lighting_mission_id(const std::string &mission_id,
                                       const std::string &arena_lighting,
                                       bool daytime_lighting) {
  if (!arena_lighting.empty())
    return arena_lighting;
  if (!daytime_lighting || sealed_mission(mission_id) ||
      !resolve_mission_lighting(mission_id).has_profile)
    return mission_id;
  return std::string(daytime_lighting_mission);
}
// Daytime Lighting in a sealed interior (#1287): there is no sky or sun to let in,
// so its own fill rises to near daylight instead. It replaces the mission's or
// the pack's fill and the extra SDR boost that went with it. SDR output also gets
// a shadow lift that HDR does not, so HDR needs twice the fill to look as bright.
inline void apply_daytime_interior(sun::Settings &settings) {
  if (!settings.enabled)
    return;
  settings.ambient_color = {1.f, .97f, .92f};
  constexpr float sdr_fill = 1.f;
  constexpr float hdr_fill = 2.f;
  settings.ambient = hdr_fill;
  settings.sdr_ambient_multiplier = sdr_fill / hdr_fill;
}
// Start from immutable configuration on every transition. Unknown/failure/reset
// must never inherit the preceding mission's colour or directional intensity.
inline sun::Settings
mission_sun_settings(const sun::Settings &base,
                     const ResolvedMissionLighting &mission, bool enabled,
                     bool explicit_angles,
                     const platform::prepared::EnvironmentSelection *environment = nullptr,
                     const std::string &mission_id = {}) {
  auto result = base;
  if (!enabled || !base.enabled || !mission.has_profile || !mission.environment)
    return result;
  const auto &profile = *mission.environment;
  if (!explicit_angles) {
    result.azimuth = profile.azimuth;
    result.elevation = profile.elevation;
  }
  result.color = profile.sun_color;
  result.strength = mission.policy.suppress_sun ? 0.f : profile.sun_strength;
  result.ambient_color = profile.ambient_color;
  result.ambient = profile.ambient_strength;
  result.disc_width = mission.policy.suppress_sun ? 0.f : profile.disc_width;
  result.night_world_gain = profile.night_world_gain;
  const std::string_view id = profile.id;
  result.sdr_extra_shadow_lift = mission_id == "c1m2" ? .9f : 0.f;
  // Night and sealed missions are too dark to play on an SDR display without
  // extra fill (#549, #1283). HDR output never uses this multiplier.
  const bool night = id == "c1m2" || id == "c1m3" || id == "c3m5" || id == "c3m6" ||
                     id == "c4m1" || id == "c4m2";
  result.sdr_ambient_multiplier = mission.policy.inside || night ? 1.4f : 1.f;
  if (id == "c1m3") {
    // Keeps the fill the owner picked for #551: 0.10 * 1.2 * 11.023497. The
    // mission's own ambient has since risen from 0.10 to 0.45.
    result.sdr_ambient_multiplier = 2.4496660f;
  }
  result.suppress_sky = mission.policy.suppress_sky;
  result.sky_source = static_cast<float>(mission.policy.sky_source);
  result.sky_tint = profile.sky_tint;
  result.sky_brightness = profile.sky_brightness;
  result.glow_color = profile.sky_glow_color;
  result.glow_strength = profile.sky_glow_strength;
  result.glow_focus = profile.sky_glow_focus;
  result.anti_brightness = profile.sky_grade[0];
  result.anti_saturation = profile.sky_grade[1];
  result.anti_haze = profile.sky_grade[2];
  result.horizon_low = profile.horizon_low;
  result.horizon = profile.horizon_high;
  result.haze_color = profile.haze_color;
  result.haze_manual = true;
  result.sky_active = result.haze_active = result.sky_shading = true;
  if (environment && !mission_id.empty()) {
    const auto found = environment->mission_ambient.find(mission_id);
    if (found != environment->mission_ambient.end()) {
      result.ambient_color = found->second.color;
      result.ambient = found->second.strength;
    }
    const auto found_sky = environment->mission_sky.find(mission_id);
    if (found_sky != environment->mission_sky.end()) {
      result.sky_tint = found_sky->second.tint;
      result.sky_brightness = found_sky->second.brightness;
    }
    const auto found_glow = environment->mission_sky_glow.find(mission_id);
    if (found_glow != environment->mission_sky_glow.end()) {
      result.glow_color = found_glow->second.color;
      result.glow_strength = found_glow->second.strength;
      result.glow_focus = found_glow->second.focus;
    }
    const auto found_horizon = environment->mission_horizon.find(mission_id);
    if (found_horizon != environment->mission_horizon.end() &&
        !result.suppress_sky) {
      result.horizon_low = found_horizon->second.low;
      result.horizon = found_horizon->second.high;
    }
  }
  return result;
}
} // namespace mw34::campaign
