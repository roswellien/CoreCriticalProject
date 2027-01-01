#pragma once

#include "campaign_sun_settings.hpp"
#include "platform/map_lighting.hpp"

namespace mw34::campaign {
// Ours (#1019): map profiles have open-air policy even on a sealed stock base.
inline ResolvedMissionLighting resolve_map_lighting() {
  const auto& map = platform::map_lighting();
  if (!map) return {};
  return {true, &*map, resolve_environment_policy("", map->is_interior)};
}

inline std::string map_lighting_mission_id(const std::string& mission_id,
                                          const std::string& arena, bool daytime) {
  const auto& map = platform::map_lighting();
  if (!map) return lighting_mission_id(mission_id, arena, daytime);
  if (!arena.empty()) return arena;
  if (daytime && !map->is_interior) return std::string(daytime_lighting_mission);
  return "map";
}

inline ResolvedMissionLighting resolve_map_mission_lighting(const std::string& id) {
  if (id == "map") return resolve_map_lighting();
  return resolve_mission_lighting(id);
}

inline sun::Settings map_mission_sun_settings(
    const sun::Settings& base, const ResolvedMissionLighting& mission, bool enabled,
    bool explicit_angles, const platform::prepared::EnvironmentSelection* environment,
    const std::string& id) {
  // Stock mission pack overrides and stock SDR corrections cannot recolour a map's profile.
  return mission_sun_settings(base, mission, enabled, explicit_angles,
                              id == "map" ? nullptr : environment, id == "map" ? "" : id);
}

inline ResolvedMissionLighting map_rain_lighting(const std::string& mission_id,
                                                const std::string& arena,
                                                const ResolvedMissionLighting& resolved) {
  if (!arena.empty()) return resolved;
  if (platform::map_lighting()) return resolve_map_lighting();
  return resolve_mission_lighting(mission_id);
}
}  // namespace mw34::campaign
