#pragma once
// The Core Critical world rain (#997). The game side (mech3/world_rain.cpp)
// queues falling streaks and landing splashes as untextured polygons labelled
// EffectSpriteKind::Rain. Here the renderer lights them like the world around
// them and the shader draws their shapes from the UVs (d3d_scene.frag,
// kRainFlag): a soft streak, or a ring and crown of droplets that shows only
// where it touches a surface.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "canopy_drops.hpp"
#include "platform/blast_sheets.h"
#include "platform/producer_view.h"
#include "platform/render3d.h"
#include "soft_sprite_edges.hpp"
#include "sun_lighting.hpp"

namespace mw34::world_rain {

// The TL shader reads this tag as rain. The model variant reserves it for cockpit opacity.
inline constexpr std::uint32_t kRainFlag = 1U << 8;
// A rain polygon whose u starts here is the cockpit glass (mech3/world_rain.h
// kCanopyFieldU): drawn with the water field texture over a scene colour copy.
inline constexpr float kCanopyFieldU = 12.0f;

// The scene light a drop takes. Water lets most light through, so a drop
// shows mainly the sky light around it plus a little of the sun.
struct RainLight {
  std::array<float, 3> sun_color{};  // colour times strength
  std::array<float, 3> ambient{};    // fill colour times strength
};
inline constexpr float kSunShare = 0.35f;
// Drops are brighter than the light falling on a matte surface: they refract
// the bright sky behind them towards the eye.
inline constexpr float kSkyGain = 2.4f;
// Even at night a little light catches the drops (the owner's faint moonlight
// direction, 2026-12-01), so rain never vanishes on a dark map.
inline constexpr float kNightFloor = 0.12f;

// A drop's packed colour: the stock rain colour's hue (the mission's own
// "color", c4's 128 128 172 a cool blue-grey) at the brightness of the scene
// light. Alpha (the game side's fade) is kept.
inline std::uint32_t lit_colour(std::uint32_t original, const RainLight &light) {
  const float own[3] = {float((original >> 16) & 0xffU), float((original >> 8) & 0xffU),
                        float(original & 0xffU)};
  const float peak = std::max({own[0], own[1], own[2], 1.0f});
  std::uint32_t packed = original & 0xff000000U;
  for (int c = 0; c < 3; ++c) {
    const float shade = std::max(kNightFloor, (light.ambient[c] + light.sun_color[c] * kSunShare) * kSkyGain);
    const float value = std::clamp(own[c] / peak * shade, 0.0f, 1.0f);
    packed |= std::uint32_t(value * 255.0f + 0.5f) << (16 - 8 * c);
  }
  return packed;
}

// Wetness (0 dry .. 1 soaked): one value for the whole scene that rises while
// it rains and falls after. Heavy rain soaks the world in about a minute,
// light rain takes two and leaves it less wet; once the rain stops it dries
// over about three minutes.
inline constexpr float kSoakSecondsLight = 120.0f, kSoakSecondsHeavy = 60.0f;
inline constexpr float kDrySeconds = 180.0f;
// A frame longer than this (a pause, a load) counts as this long.
inline constexpr float kLongestStep = 0.5f;
inline float wetness_target(float intensity) {
  return intensity > 0.0f ? std::clamp(0.55f + 0.45f * intensity, 0.0f, 1.0f) : 0.0f;
}
inline float next_wetness(float wetness, float intensity, float seconds) {
  const float step = std::clamp(seconds, 0.0f, kLongestStep);
  const float target = wetness_target(std::clamp(intensity, 0.0f, 1.0f));
  if (wetness < target) {
    const float soak = kSoakSecondsLight + (kSoakSecondsHeavy - kSoakSecondsLight) * std::clamp(intensity, 0.0f, 1.0f);
    return std::min(target, wetness + step / soak);
  }
  return std::max(target, wetness - step / kDrySeconds);
}

// Puddles (0 none .. 1 full): water collecting in low spots and on flat
// ground. Slower than the wetness: they take about six minutes to reach the
// depth the rain can give them, which is less in light rain; once the rain stops
// they shrink away over about seven minutes. The two constants are the seconds
// for a rise from 0 to 1, which only a downpour reaches.
inline constexpr float kPuddleSecondsLight = 720.0f, kPuddleSecondsHeavy = 360.0f;
inline constexpr float kPuddleDrySeconds = 420.0f;
inline float next_puddles(float puddles, float intensity, float seconds) {
  const float step = std::clamp(seconds, 0.0f, kLongestStep);
  const float strength = std::clamp(intensity, 0.0f, 1.0f);
  const float target = strength > 0.0f ? 0.4f + 0.6f * strength : 0.0f;
  if (puddles < target) {
    const float fill = kPuddleSecondsLight + (kPuddleSecondsHeavy - kPuddleSecondsLight) * strength;
    return std::min(target, puddles + step / fill);
  }
  return std::max(target, puddles - step / kPuddleDrySeconds);
}

// A rain polygon whose u starts at or above this is the wet screen pass
// (mech3/world_rain.h kWetScreenU, 100 plus the view ray): drawn once after
// the opaque world over a copy of its colour and depth, it reflects the scene
// in wet surfaces and puddles (d3d_scene.frag).
inline constexpr float kWetScreenMarkerU = 50.0f;
// At or above this, the effects reflection pass (mech3/world_rain.h
// kEffectsReflectionU, 200 plus the view ray), drawn additively after every
// effect over a second scene copy.
inline constexpr float kEffectsReflectionMarkerU = 150.0f;

// The rain draws' u for a lightning bolt (mech3/world_rain.h kBoltU).
inline constexpr float kBoltU = 8.0f;

// The scene's light while lightning flashes: `lightning` is the flash (0
// none, about 1.5 at a close strike's peak), azimuth and elevation (degrees).
// Above a faint glimmer the flash takes the sun's place, so the sun's shadow
// map is cast from the strike for that moment; the sun's disc is hidden. The
// fill light and the sky brighten with the flash and the sky glows toward it.
inline constexpr float kFlashSunTakeover = 0.12f;
inline constexpr float kFlashStrength = 2.6f;
inline constexpr float kFlashFill = 1.6f;
inline constexpr float kFlashSky = 2.2f;
inline mw34::sun::Settings with_lightning(const mw34::sun::Settings &base,
                                          const std::array<float, 3> &lightning) {
  const float flash = std::clamp(lightning[0], 0.0f, 2.0f);
  if (!(flash > 0.0f) || !base.enabled)
    return base;
  mw34::sun::Settings lit = base;
  const std::array<float, 3> cold{0.78f, 0.85f, 1.0f};
  const float fill = 1.0f + kFlashFill * flash;
  lit.ambient = base.ambient * fill;
  for (int c = 0; c < 3; ++c) {
    lit.hemisphere_sky[c] = base.hemisphere_sky[c] * fill;
    lit.hemisphere_ground[c] = base.hemisphere_ground[c] * (1.0f + 0.5f * kFlashFill * flash);
  }
  lit.sky_brightness = base.sky_brightness * (1.0f + kFlashSky * flash);
  lit.glow_color = cold;
  lit.glow_strength = std::max(base.glow_strength, 1.2f * flash);
  if (flash > kFlashSunTakeover) {
    lit.azimuth = lightning[1];
    lit.elevation = std::clamp(lightning[2], 8.0f, 85.0f);
    lit.color = cold;
    lit.strength = kFlashStrength * flash;
    lit.disc_width = 0.0f;
  }
  return lit;
}

// How much water a surface soaks up rather than holds on top (0 sealed .. 1
// porous): porous ground darkens a lot and shines little; painted metal
// darkens little and carries a bright film. From a surface material's
// roughness and metalness where the material packs give them.
inline constexpr float kMechPorosity = 0.15f;
inline constexpr float kGroundPorosity = 0.65f;
inline float material_porosity(float roughness, float metallic) {
  return std::clamp(roughness * (1.0f - metallic) * 1.1f, 0.1f, 0.9f);
}

// What a world TL sprite contributes to the isolated wet effects reflection
// mask (#1074). Light covers combat flashes, beams, explosions, exhaust and
// lightning (full reach); Fire covers persistent flames (faded to nearby
// puddles and rejected off the reflected ray).
enum class EffectsReflectionSource : std::uint8_t {
  None = 0,
  Light = 1,
  Fire = 2,
};

// Stock MWFX1 kind 6 covers both persistent fires (smaller radius) and big
// explosions (larger radius); radii up to this threshold classify as Fire.
inline constexpr float kFireCatalogMaxRadius = 36.0f;

struct EffectsReflectionSprite {
  bool hud{};
  bool sharp{};
  bool depth_only{};
  bool blend{};
  bool depth_write{};
  bool multiply{};
  bool brighten{};
  bool subtract{};
  ::platform::EffectSprite effect_sprite{};
  float first_u{};
  std::string_view texture_name{};
  unsigned catalog_kind{};  // MWFX1 emitter kind (1..6), 0 when catalog absent
  float catalog_radius{};   // MWFX1 emitter radius, 0 when catalog absent
};

inline EffectsReflectionSource effects_reflection_source(const EffectsReflectionSprite &sprite) {
  const bool special_blend = sprite.multiply || sprite.brighten || sprite.subtract;
  if (sprite.hud || sprite.sharp || sprite.depth_only || !sprite.blend || sprite.depth_write ||
      special_blend)
    return EffectsReflectionSource::None;

  switch (sprite.effect_sprite.kind) {
    case ::platform::EffectSpriteKind::Rain: {
      const bool is_lightning_bolt =
          sprite.first_u >= kBoltU && sprite.first_u < kBoltU + 2.0f;
      return is_lightning_bolt ? EffectsReflectionSource::Light : EffectsReflectionSource::None;
    }
    case ::platform::EffectSpriteKind::MissileExhaust:
    case ::platform::EffectSpriteKind::BlastFire:
      return EffectsReflectionSource::Light;
    case ::platform::EffectSpriteKind::BlastSmoke:
    case ::platform::EffectSpriteKind::MissileTrail:
      return EffectsReflectionSource::None;
    case ::platform::EffectSpriteKind::BlastSheet: {
      if (sprite.effect_sprite.sheet >= ::platform::kBlastSheetCount)
        return EffectsReflectionSource::None;
      const auto sheet = static_cast<::platform::BlastSheet>(sprite.effect_sprite.sheet);
      switch (sheet) {
        case ::platform::BlastSheet::FireballRadial:
        case ::platform::BlastSheet::FireballDome:
        case ::platform::BlastSheet::ReactorMushroom:
          return EffectsReflectionSource::Light;
        case ::platform::BlastSheet::FlamesBurning:
          return EffectsReflectionSource::Fire;
        case ::platform::BlastSheet::SmokeBillow:
        case ::platform::BlastSheet::SmokeWisp:
        case ::platform::BlastSheet::DustBurst:
          return EffectsReflectionSource::None;
      }
      return EffectsReflectionSource::None;
    }
    case ::platform::EffectSpriteKind::None:
      break;
  }

  if (sprite.catalog_kind >= 1U && sprite.catalog_kind <= 5U)
    return EffectsReflectionSource::Light;
  if (sprite.catalog_kind == 6U) {
    const bool is_persistent_fire =
        std::isfinite(sprite.catalog_radius) && sprite.catalog_radius <= kFireCatalogMaxRadius;
    return is_persistent_fire ? EffectsReflectionSource::Fire : EffectsReflectionSource::Light;
  }
  if (sprite.catalog_kind != 0U)
    return EffectsReflectionSource::None;

  // Fallback when no MWFX1 catalog entry is available: match known emissive
  // effect texture name prefixes case-insensitively.
  if (mw34::soft_edges::starts_with_lowercase(sprite.texture_name, "fire_f"))
    return EffectsReflectionSource::Fire;
  constexpr std::array<std::string_view, 17> kLightPrefixes{
      "beamblue",      "beamgrn",       "beamred",        "gausmuz",     "ppcmuz",
      "macblst",       "ppc_trail",     "gaustrail",      "impact",      "mgun_impact",
      "laser_impact_", "green_exp",     "blue_starburst", "red_starburst", "nuke",
      "spark_part",    "ric_yellow"};
  for (const auto prefix : kLightPrefixes)
    if (mw34::soft_edges::starts_with_lowercase(sprite.texture_name, prefix))
      return EffectsReflectionSource::Light;
  return EffectsReflectionSource::None;
}

// Tracks a single scene's valid wet-base -> wet-effects collection interval (#1074).
// Armed only after a main-world wet base pass is submitted and reset on clears,
// view/generation changes, or consumption so quiet frames skip all copies and
// stale frames never leak sources.
struct EffectsReflectionGate {
  bool active{};
  std::uint64_t producer_generation{};
  std::size_t collected_count{};

  static bool is_main_world_view(const ::platform::ProducerView &view) noexcept {
    return view.present && view.purpose == ::platform::ProducerPurpose::MainWorld &&
           view.producer_generation != 0;
  }

  void reset() noexcept {
    active = false;
    producer_generation = 0;
    collected_count = 0;
  }

  void on_clear() noexcept { reset(); }

  bool arm(const ::platform::ProducerView &view) noexcept {
    reset();
    if (!is_main_world_view(view))
      return false;
    active = true;
    producer_generation = view.producer_generation;
    return true;
  }

  bool can_collect(bool is_model, bool is_hud, const ::platform::ProducerView &view,
                   EffectsReflectionSource source) const noexcept {
    if (!active || is_model || is_hud || source == EffectsReflectionSource::None)
      return false;
    return is_main_world_view(view) && view.producer_generation == producer_generation;
  }

  void note_collected() noexcept { ++collected_count; }

  bool should_run_effects_pass(bool soft_edges_ready,
                               const ::platform::ProducerView &view) const noexcept {
    return active && soft_edges_ready && collected_count > 0 && is_main_world_view(view) &&
           view.producer_generation == producer_generation;
  }
};

}  // namespace mw34::world_rain
