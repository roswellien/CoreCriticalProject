#pragma once
// The Core Critical missile exhaust (#895). The game side (mech3/
// missile_exhaust.cpp) queues each flying rocket's flame as untextured
// polygons labelled EffectSpriteKind::MissileExhaust and labels the puffs of
// missile smoke trails EffectSpriteKind::MissileTrail. Here the renderer
// draws the flame procedurally (d3d_scene.frag, kExhaustFlag), shades trail
// puffs, and lights the ground from the nozzles.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "renderer/effect_light_ranking.hpp"

namespace mw34::missile_exhaust {

// Draw flag bit in Push::mode[0] (mode.x in the shaders). Bits 1, 2, 4, 8, 16,
// 32, 64, 128, 512, 1024, 2048, 4096 (soft_sprite_edges.hpp), 14 and 15 are
// taken; model draws use 16 and up, but this flag is only set on TL draws.
inline constexpr std::uint32_t kExhaustFlag = 1U << 13;

// The nozzle light: the October exhaust's orange and reach. The strength is
// chosen by the owner from captures; it sits between #882's dimmed fire
// light (0.075) and impact flash (0.75).
inline constexpr std::array<float, 3> kLightColor{1.0f, 0.36f, 0.06f};
inline constexpr float kLightRadius = 8.0f;
inline constexpr float kMissileLightStrength = 0.6f;
// At most this many rocket lights a frame, nearest the camera first, so a
// salvo leaves the shared light budget for everything else.
inline constexpr unsigned kMaxLights = 8;

// The sun and fill a trail puff is shaded with, from the frame's lighting.
struct TrailLight {
  std::array<float, 3> sun_direction{};  // unit, towards the sun
  std::array<float, 3> sun_color{};      // colour times strength
  std::array<float, 3> ambient{};        // fill colour times strength
  bool warm = false;                     // the nozzle light is on (dynamic lighting)
};

// A puff's young part is warm from the flame, then it greys out: fully
// neutral by kWarmLife of its life.
inline constexpr float kWarmLife = 0.30f;
inline constexpr std::array<float, 3> kWarmColor{1.0f, 0.62f, 0.34f};
inline constexpr float kWarmWeight = 0.75f;
// Old smoke is a little darker than fresh smoke.
inline constexpr float kAgeDarkening = 0.20f;
// Wrapped lighting: the shadowed side of a puff keeps this share of the sun,
// as light passes through thin smoke.
inline constexpr float kSunWrap = 0.6f;

// The colour multiplier for one corner of a trail puff. `lit` is the cosine
// between the corner's direction from the puff centre and the sun direction
// (-1 away from the sun, 1 towards it); `life_fraction` the puff's age over
// its lifetime. The result is 0..1 per channel: the puff's vertex colour.
inline std::array<float, 3> trail_corner_colour(float lit, float life_fraction, const TrailLight &light) {
  const float t = std::clamp(life_fraction, 0.0f, 1.0f);
  const float sun = kSunWrap + (1.0f - kSunWrap) * std::clamp(lit, -1.0f, 1.0f);
  std::array<float, 3> out{};
  for (int c = 0; c < 3; ++c) {
    const float shade = light.ambient[c] + light.sun_color[c] * sun;
    out[c] = std::clamp(shade * (1.0f - kAgeDarkening * t), 0.0f, 1.0f);
  }
  if (light.warm) {
    const float warm = std::clamp(1.0f - t / kWarmLife, 0.0f, 1.0f) * kWarmWeight;
    for (int c = 0; c < 3; ++c) out[c] = out[c] + (kWarmColor[c] - out[c]) * warm;
  }
  return out;
}

// The packed vertex colour: the puff's own colour times that multiplier,
// keeping its alpha (the fade). Shipped trails draw white, but a modded
// puffer with colour keys keeps its colour, only shaded.
inline std::uint32_t pack_corner(const std::array<float, 3> &colour, std::uint32_t original) {
  auto channel = [&](int c, int shift) {
    const float own = float((original >> shift) & 0xffU) / 255.0f;
    const float shaded = std::clamp(colour[c], 0.0f, 1.0f) * own;
    return std::uint32_t(std::lround(shaded * 255.0f)) << shift;
  };
  return (original & 0xff000000U) | channel(0, 16) | channel(1, 8) | channel(2, 0);
}

// A nozzle light's source ids: weapon lights, apart from the observed effect
// lights (low ids), fixtures (1 << 62) and headlights (1 << 63).
inline constexpr std::uint64_t kLightSourceBase = 1ULL << 61;
// The light sits a little behind the nozzle, inside the flame (October's
// 0.15 body lengths).
inline constexpr float kLightBehindNozzle = 0.15f;

struct Nozzle {
  std::uint64_t id = 0;  // stable while the body flies (StableIds)
  std::array<float, 3> position{};
};

// The rocket lights for a frame: the kMaxLights nozzles nearest the eye, as
// weapon point lights. Ties keep the bodies' order.
inline std::vector<effects::Candidate> nozzle_lights(std::vector<Nozzle> nozzles, const effects::Point &eye) {
  auto distance2 = [&](const Nozzle &nozzle) {
    float sum = 0;
    for (int c = 0; c < 3; ++c) {
      const float d = nozzle.position[c] - eye[c];
      sum += d * d;
    }
    return sum;
  };
  std::stable_sort(nozzles.begin(), nozzles.end(),
                   [&](const Nozzle &a, const Nozzle &b) { return distance2(a) < distance2(b); });
  if (nozzles.size() > kMaxLights)
    nozzles.resize(kMaxLights);
  std::vector<effects::Candidate> out;
  out.reserve(nozzles.size());
  for (const Nozzle &nozzle : nozzles) {
    effects::Candidate light{};
    light.weapon = true;
    light.source = kLightSourceBase + nozzle.id;
    light.light.start = {nozzle.position[0], nozzle.position[1], nozzle.position[2], kLightRadius};
    light.light.end = {nozzle.position[0], nozzle.position[1], nozzle.position[2], 0.0f};  // a point
    light.light.color = {kLightColor[0], kLightColor[1], kLightColor[2], kMissileLightStrength};
    out.push_back(light);
  }
  return out;
}

// Ids that stay the same while a body keeps appearing, frame after frame. A
// body missing for one update gets a new id when it comes back (its pool slot
// may hold a new shot by then), so a light's smoothing never jumps between
// rockets.
class StableIds {
public:
  std::vector<std::uint64_t> assign(const std::vector<std::uint64_t> &keys) {
    std::unordered_map<std::uint64_t, std::uint64_t> kept;
    std::vector<std::uint64_t> out;
    out.reserve(keys.size());
    for (std::uint64_t key : keys) {
      auto found = ids_.find(key);
      const std::uint64_t id = found != ids_.end() ? found->second : next_++;
      kept[key] = id;
      out.push_back(id);
    }
    ids_ = std::move(kept);
    return out;
  }
  void clear() { ids_.clear(); }

private:
  std::unordered_map<std::uint64_t, std::uint64_t> ids_;
  std::uint64_t next_ = 1;
};

} // namespace mw34::missile_exhaust
