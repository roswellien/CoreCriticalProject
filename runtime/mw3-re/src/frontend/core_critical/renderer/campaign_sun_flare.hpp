#pragma once
#include "campaign_environment_policy.hpp"
#include "sun_lighting.hpp"
#include "gamez/zrender/zrndr_flare.h"

namespace mw34::campaign {

inline zrndr::SunFlareState resolve_sun_flare(
    bool lighting_on, bool profile_resolved, bool world_has_governed_sun,
    SkySource sky_source, const sun::Settings& final_sun) noexcept {
  if (!lighting_on || !profile_resolved || !world_has_governed_sun) return {};
  zrndr::SunFlareState state{};
  state.governed = true;
  state.draw = sky_source == SkySource::ClearDay || sky_source == SkySource::Twilight;
  if (state.draw) {
    const auto direction = sun::uniform({}, final_sun).direction;
    for (int i = 0; i < 3; ++i) state.direction[i] = direction[i];
  }
  return state;
}

} // namespace mw34::campaign
