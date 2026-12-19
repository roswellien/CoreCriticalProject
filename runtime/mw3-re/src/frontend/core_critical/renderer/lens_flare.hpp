#pragma once

#include "campaign_environment_policy.hpp"
#include "gamez/zrender/zrndr_flare.h"
#include "platform/producer_view.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

namespace mw34::flare {

constexpr unsigned kLampSlots = 64;
constexpr unsigned kSourceSlots = 1 + kLampSlots;
constexpr float kResponseSeconds = .070f;

struct Point {
  float x, y;
};

inline Point framebuffer_point(Point pixel, const platform::ProducerRect &canvas,
                               Point extent) {
  return {(pixel.x - float(canvas.x)) * extent.x / float(canvas.width),
          (pixel.y - float(canvas.y)) * extent.y / float(canvas.height)};
}

inline std::optional<Point> project_sun(const std::array<float, 4> &direction,
                                       const platform::ProducerView &view,
                                       Point extent) {
  if (!view.canvas_available || view.canvas.width <= 0 || view.canvas.height <= 0)
    return {};
  // The captured camera is camera-to-world with the GameZ axes. Its rigid
  // inverse rotates a world direction by these rows, with no translation (w=0).
  const auto axis = [&](unsigned i) {
    return direction[0] * view.camera[i] + direction[1] * view.camera[i + 1] +
           direction[2] * view.camera[i + 2];
  };
  const float z = axis(6);
  const auto &p = view.projection;
  if (!(z > 0) || !(p.near_z > 0) || !(p.fx_near > 0) || !(p.fy_near > 0))
    return {};
  const float inv_z = p.near_z / z;
  const Point pixel{p.cx + axis(0) * p.fx_near * inv_z,
                    p.cy + axis(3) * p.fy_near * inv_z};
  if (!std::isfinite(pixel.x) || !std::isfinite(pixel.y))
    return {};
  return framebuffer_point(pixel, view.canvas, extent);
}

inline float edge_fade(Point uv) {
  const float edge = std::min({uv.x, uv.y, 1.f - uv.x, 1.f - uv.y});
  const float t = std::clamp(edge / .075f, 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}

inline float smoothing_weight(float seconds) {
  return -std::expm1(-std::max(seconds, 0.f) / kResponseSeconds);
}

inline bool mission_sun_glare(bool campaign_lighting, bool has_profile,
                              bool governed_sun, campaign::SkySource sky) {
  return campaign_lighting && has_profile && governed_sun &&
         (sky == campaign::SkySource::ClearDay || sky == campaign::SkySource::Twilight);
}

class LampSlots {
public:
  struct Slot {
    unsigned index{};
    bool reset{true};
  };

  // The producer supplies up to kLampSlots distinct visible lamps. Reserve
  // continuing lamps first so newly visible lamps cannot take their history.
  std::array<Slot, kLampSlots> assign(const std::vector<zrndr::LampIdentity> &lamps) {
    if (lamps.size() > kLampSlots)
      throw std::invalid_argument("Too many lens flare lamps");
    if (std::any_of(lamps.begin(), lamps.end(), [](const auto &lamp) {
          return lamp.node_life == 0;
        }))
      throw std::invalid_argument("Lens flare lamp requires a live node");
    std::array<Slot, kLampSlots> slots{};
    std::array<zrndr::LampIdentity, kLampSlots> current{};
    for (unsigned i = 0; i < lamps.size(); ++i) {
      const auto previous = std::find(previous_.begin(), previous_.end(), lamps[i]);
      if (previous == previous_.end())
        continue;
      const auto index = unsigned(previous - previous_.begin());
      slots[i] = {index, false};
      current[index] = lamps[i];
    }
    unsigned free = 0;
    for (unsigned i = 0; i < lamps.size(); ++i) {
      if (!slots[i].reset)
        continue;
      while (current[free].node_life)
        ++free;
      slots[i].index = free;
      current[free] = lamps[i];
    }
    previous_ = current;
    return slots;
  }

private:
  std::array<zrndr::LampIdentity, kLampSlots> previous_{};
};

struct Source {
  Point uv;
  std::array<float, 3> color;
  float depth;  // reversed scene depth
  float gain;
  unsigned slot;  // zero is reserved for the sun
  bool reset;
  // Size of the drawn glow as a fraction of the screen's short side. Zero
  // keeps the fixed lamp size; fires and explosions set it (#885).
  float glow_radius{0};
};

// A fire or explosion in the world that should show a soft glow (#885).
struct WorldGlow {
  std::array<float, 3> position; // world units
  std::array<float, 3> color;
  float light_radius; // how far its light reaches, world units
  float power;        // its glow strength; a steady fire is 0.075, a blast 0.12
};

// The glow is this fraction of the light's reach: a fire lighting 28 units
// around it shows a glow about 7 units across its radius, a little larger
// than the flames themselves.
inline constexpr float kGlowRadiusPerLightRadius = .25f;
// Glow brightness per unit of glow strength. The glow is added on top of the
// picture, so it stays well under 1 to tint the flames' surroundings without
// washing them out. The owner asked for a faint glow: a steady fire glows at
// 0.075 x 0.35 and a blast at 0.12 x 0.35. #882 later raised a burning fire's
// ground light to 0.5; FireGlow::power leaves that out (see
// ObservedLights::FireGlow), so neither glow changed.
inline constexpr float kGlowGainPerPower = .35f;
// A fire right in front of the camera must not cover the whole screen.
inline constexpr float kGlowMaxRadius = .30f;
inline constexpr float kGlowMinRadius = .002f;
// The fire's own sprites and the wreck under it sit around the light's centre
// and would hide it from the depth test, so the test point is moved this
// fraction of the light's reach towards the camera. It matches how far apart
// sprites of one fire may be. The point never comes nearer than halfway between
// the near plane and the fire: otherwise a fire within that lead of the camera
// would be tested at the near plane, where nothing can hide it, and would glow
// through the cockpit and through cover right in front of the player.
inline constexpr float kGlowDepthLeadPerLightRadius = .5f;

// Where a fire's glow lands on screen, or nothing when it is behind the camera
// or off screen. The slot and reset fields are filled in by the caller.
inline std::optional<Source> project_glow(const WorldGlow &glow,
                                         const platform::ProducerView &view) {
  if (!view.canvas_available || view.canvas.width <= 0 || view.canvas.height <= 0)
    return {};
  const auto &p = view.projection;
  if (!(p.near_z > 0) || !(p.fx_near > 0) || !(p.fy_near > 0))
    return {};
  // The camera matrix holds three axis rows, then the camera's position.
  const std::array<float, 3> from_camera{glow.position[0] - view.camera[9],
                                         glow.position[1] - view.camera[10],
                                         glow.position[2] - view.camera[11]};
  const auto along_axis = [&](unsigned row) {
    return from_camera[0] * view.camera[row] + from_camera[1] * view.camera[row + 1] +
           from_camera[2] * view.camera[row + 2];
  };
  const float distance = along_axis(6);
  if (!(distance > p.near_z))
    return {};
  const float inverse_distance = p.near_z / distance;
  const Point pixel{p.cx + along_axis(0) * p.fx_near * inverse_distance,
                    p.cy + along_axis(3) * p.fy_near * inverse_distance};
  if (!std::isfinite(pixel.x) || !std::isfinite(pixel.y))
    return {};
  const Point uv = framebuffer_point(pixel, view.canvas, {1, 1});
  if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1))
    return {};

  const float world_radius = glow.light_radius * kGlowRadiusPerLightRadius;
  const float pixel_radius = world_radius * p.fx_near * inverse_distance;
  const float short_side = float(std::min(view.canvas.width, view.canvas.height));
  const float glow_radius = std::min(pixel_radius / short_side, kGlowMaxRadius);
  const float gain = std::clamp(glow.power * kGlowGainPerPower, 0.f, 1.f) * edge_fade(uv);
  if (!(glow_radius >= kGlowMinRadius) || !(gain > 0))
    return {};

  // Scene depth is near/distance, so larger values are nearer the camera.
  const float depth_lead = glow.light_radius * kGlowDepthLeadPerLightRadius;
  const float halfway_to_fire = (distance + p.near_z) * .5f;
  const float test_distance = std::max(distance - depth_lead, halfway_to_fire);
  const float depth = p.near_z / test_distance;
  return Source{uv, glow.color, depth, gain, 0, true, glow_radius};
}

struct Frame {
  std::vector<Source> sources;
  std::uint64_t world_view{};
  float weight{};
};

// std430 layout shared with the visibility and draw shaders. Radii use
// normalized axes independently so one-axis SSAA still resolves to a circle.
struct alignas(16) SampleSource {
  std::array<float, 4> disc;
  float depth;
  std::uint32_t slot, reset, pad{};
};
struct alignas(16) Sprite {
  std::array<float, 4> quad;
  std::array<float, 4> color;
  std::array<std::uint32_t, 4> options;
};
static_assert(sizeof(SampleSource) == 32 && sizeof(Sprite) == 48);

inline void append_sprites(std::vector<Sprite> &sprites, const Source &source,
                           Point units) {
  const auto append = [&](Point at, float radius, float gain,
                          const std::array<float, 3> &tint, unsigned shape) {
    sprites.push_back({{at.x, at.y, radius * units.x, radius * units.y},
                       {source.color[0] * tint[0], source.color[1] * tint[1],
                        source.color[2] * tint[2], source.gain * gain},
                       {source.slot, shape, 0, 0}});
  };
  constexpr std::array<float, 3> white{1.f, 1.f, 1.f};
  if (source.slot != 0) {
    const bool fire_glow = source.glow_radius > 0;
    // A fire's glow carries its own size and its full brightness in the gain.
    const float radius = fire_glow ? source.glow_radius : .027f;
    const float brightness = fire_glow ? 1.f : .23f;
    append(source.uv, radius, brightness, white, 0);
    return;
  }
  append(source.uv, .031f, .29f, white, 0);
  append(source.uv, .147f, .15f, {1.f, .85f, .67f}, 0);
  struct Ghost {
    float along, radius, gain;
    std::array<float, 3> tint;
  };
  constexpr Ghost ghosts[] = {
      {.36f, .023f, .030f, {.72f, 1.f, .84f}},
      {.77f, .039f, .022f, {1.f, .72f, .46f}},
      {1.27f, .017f, .035f, {.62f, .85f, 1.f}},
      {1.66f, .049f, .018f, {.89f, 1.f, .70f}}};
  for (const auto &ghost : ghosts) {
    const Point at{source.uv.x + (.5f - source.uv.x) * ghost.along,
                   source.uv.y + (.5f - source.uv.y) * ghost.along};
    append(at, ghost.radius, ghost.gain, ghost.tint, 1);
  }
}

} // namespace mw34::flare
