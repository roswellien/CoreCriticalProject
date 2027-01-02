#include "renderer_bridge_config.hpp"

#pragma once
#include "campaign_environment_policy.hpp"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mw34::sun {
struct Settings {
  bool enabled{}, normals{}, shadows{}, shadow_debug{}, weather_enabled{true};
  float azimuth{45}, elevation{35}, strength{.85f}, ambient{.30f},
      normal_strength{1.0f}, ground_normal_strength{1.0f};
  // Optional sun shadow map: half-width of the square sun-space region in
  // world units, depth-map resolution, receiver bias and shadow opacity.
  float shadow_range{200}, shadow_bias{.05f}, shadow_darkness{1};
  unsigned shadow_size{4096};
  // Linear RGB multipliers. Defaults reproduce the original warm-white sun
  // and neutral ambient fill exactly.
  std::array<float, 3> color{1, .96f, .86f}, ambient_color{1, 1, 1};
  // Sky dome and distance haze. Manual: MW34_SKY_TINT multiplies the sky
  // dome, MW34_HAZE_COLOR replaces the fog colour. Otherwise (auto) both are
  // derived from the sun/ambient colours and sun height; default colours
  // give an exact identity, so the original sky and fog are untouched.
  std::array<float, 3> sky_tint{1, 1, 1}, haze_scale{1, 1, 1}, haze_color{};
  bool sky_active{}, haze_active{}, haze_manual{}, sky_manual{};
  // Per-pixel sky shading (dome, horizon band and directional haze):
  // brightness, glow (colour, strength, focus), anti-sun brightness and
  // saturation, anti-sun haze brightness, horizon blend height.
  bool sky_shading{};
  bool suppress_sky{};
  float sky_source{1.f};
  float sky_brightness{1}, glow_strength{0}, glow_focus{2.5f},
      anti_brightness{1}, anti_saturation{1}, anti_haze{1}, horizon_low{.03f},
      horizon{.28f};
  std::array<float, 3> glow_color{1, 1, 1};

  // Campaign & dynamic weather parameters
  float rain_wetness{0.0f};
  float dust_intensity{0.0f};
  float heat_shimmer{0.0f};
  float lava_glow{0.0f};
  float valley_fog_density{0.0f};
  float valley_fog_altitude{0.0f};
  float night_world_gain{1.0f};
  float sdr_shadow_lift{0.f};
  float sdr_extra_shadow_lift{0.f};
  float sdr_ambient_multiplier{1.f};
  // Opt-in sun/moon disc angular diameter in degrees; 0 disables the disc and
  // keeps the legacy 3x3 shadow filter.
  float disc_width{0.f};
  // Terrain albedo is linear RGB and may feed the fill only after measurement.
  // Derived colours include ambient strength; display_ambient applies SDR gain.
  bool hemisphere{};
  bool ground_albedo_known{};
  float hemisphere_sky_gain{1.f}, hemisphere_ground_gain{1.f};
  std::array<float, 3> ground_albedo{}, hemisphere_sky{}, hemisphere_ground{};
};

struct TestOverride {
  bool enabled{};
  float strength{0.f};
  float ambient{0.f};
  // Angular diameter of the rendered light disc in degrees.
  float disc_width{0.f};
};

inline bool apply_test_override(Settings &settings,
                                const TestOverride &override,
                                std::string_view lighting_id,
                                bool profile_active) {
  // Every outdoor mission's sun and fill are tuned with this flag;
  // interiors have no sun.
  if (!override.enabled || !profile_active || !settings.enabled ||
      campaign::sealed_mission(lighting_id) ||
      settings.sky_source == static_cast<float>(campaign::SkySource::Interior)) {
    return false;
  }
  settings.strength = override.strength;
  settings.ambient = override.ambient;
  settings.disc_width = override.disc_width;
  return true;
}
// One colour selection for both mission haze and edge fog, including frame gaps.
// Campaign lighting already owns this replacement; never change authored ZBD colours.
inline std::array<float, 3> fog_color(const Settings &settings,
                                      std::array<float, 3> authored) {
  if (!settings.enabled || !settings.haze_active) return authored;
  if (settings.haze_manual) return settings.haze_color;
  for (unsigned channel = 0; channel < 3; ++channel)
    authored[channel] = std::fmin(1.f, authored[channel] * settings.haze_scale[channel]);
  return authored;
}
// #771: the launcher's mech normal map levels, as a fraction of the approved
// 12x-equivalent bake (Blender strength 10.20). "ultra" is today's full look;
// "light" (2x) is the default.
inline float mech_normal_strength(const std::string &level) {
  if (level == "off") return 0.f;
  if (level == "light") return 1.f / 6.f;
  if (level == "normal") return 1.f / 3.f;
  if (level == "strong") return 2.f / 3.f;
  if (level == "ultra") return 1.f;
  throw std::invalid_argument("Unknown mech normal map level: " + level);
}
inline constexpr float sdr_base_ambient_gain = 1.2f;

inline Settings display_ambient(Settings settings, bool lighting_mode_enabled, bool hdr_enabled) {
    if (settings.enabled && lighting_mode_enabled && !hdr_enabled) {
        settings.ambient *= sdr_base_ambient_gain;
        settings.ambient *= settings.sdr_ambient_multiplier;
        if (settings.hemisphere) {
            for (unsigned channel = 0; channel < 3; ++channel) {
                const float original_sky = settings.hemisphere_sky[channel];
                settings.hemisphere_sky[channel] *= sdr_base_ambient_gain;
                settings.hemisphere_sky[channel] *= settings.sdr_ambient_multiplier;
                // The SDR fill gain changes sky irradiance and its reflection.
                // Direct sunlight reflected from the ground uses the same energy as HDR.
                settings.hemisphere_ground[channel] +=
                    settings.hemisphere_ground_gain * settings.ground_albedo[channel] *
                    (settings.hemisphere_sky[channel] - original_sky);
            }
        }
        settings.sdr_shadow_lift = .78f;
    }
    return settings;
}

struct AtmosphereTints {
  float low_sun_weight{};
  std::array<float, 3> haze{}, sky{};
};
// Keep the dome and fill on the same tint arithmetic, including its float order.
inline AtmosphereTints atmosphere_tints(const Settings &settings) {
  // Low-sun weight: 0 at 30 degrees and above, 1 at 5 degrees and below.
  const float low_sun_weight =
      std::fmin(1.f, std::fmax(0.f, (30.f - settings.elevation) / 25.f));
  constexpr std::array<float, 3> neutral{1, .96f, .86f};
  std::array<float, 3> normalised_sun{}, haze{}, sky{};
  for (unsigned channel = 0; channel < 3; ++channel)
    normalised_sun[channel] = settings.color[channel] / neutral[channel];
  const float haze_mix = .3f + .55f * low_sun_weight;
  const float sky_mix = .15f + .3f * low_sun_weight;
  for (unsigned channel = 0; channel < 3; ++channel) {
    haze[channel] = settings.ambient_color[channel] +
        (normalised_sun[channel] - settings.ambient_color[channel]) * haze_mix;
    sky[channel] = settings.ambient_color[channel] +
        (normalised_sun[channel] - settings.ambient_color[channel]) * sky_mix;
  }
  return {low_sun_weight, haze, sky};
}

inline void hemisphere_colours(Settings &settings) {
  if (!settings.enabled || !settings.hemisphere || !settings.ground_albedo_known ||
      settings.sky_source == static_cast<float>(campaign::SkySource::Interior)) {
    settings.hemisphere = false;
    return;
  }
  const auto tint = atmosphere_tints(settings).sky;
  const float ambient_luminance = .2126f * settings.ambient_color[0] +
      .7152f * settings.ambient_color[1] + .0722f * settings.ambient_color[2];
  const float sky_luminance =
      .2126f * tint[0] + .7152f * tint[1] + .0722f * tint[2];
  // A black ambient and black sun need no normalisation, and must stay finite.
  const float sky_scale = sky_luminance > 0.f ? ambient_luminance / sky_luminance : 0.f;
  constexpr double radians = 3.14159265358979323846 / 180;
  const float sun_height = std::fmax(float(std::sin(settings.elevation * radians)), 0.f);
  // Flat ground reflects direct sun at sin(elevation) and the whole sky by its
  // albedo. Ground gain 1 is physical; a brighter sky also raises the bounce.
  for (unsigned channel = 0; channel < 3; ++channel) {
    settings.hemisphere_sky[channel] =
        settings.hemisphere_sky_gain * tint[channel] * sky_scale * settings.ambient;
    settings.hemisphere_ground[channel] =
        settings.hemisphere_ground_gain * settings.ground_albedo[channel] *
        (settings.color[channel] * settings.strength * sun_height +
         settings.hemisphere_sky[channel]);
  }
}

inline void atmosphere(Settings &s) {
  const bool automatic = true;
  auto tints = atmosphere_tints(s);
  const float w = tints.low_sun_weight;
  auto &haze = tints.haze;
  const auto &sky = tints.sky;
  constexpr std::array<float, 3> neutral{1, .96f, .86f};
  // Haze keeps the original fog brightness (luminance-normalised tint), dimmed
  // slightly at low sun.
  const float lum = .2126f * haze[0] + .7152f * haze[1] + .0722f * haze[2];
  const bool neutralLight =
      s.color == neutral && s.ambient_color == std::array<float, 3>{1, 1, 1};
  if (automatic && !neutralLight && lum > 1e-4f) {
    for (auto &x : haze)
      x = x / lum * (1.f - .1f * w);
    s.haze_scale = haze;
    s.sky_tint = sky;
  }
  s.sky_active = s.sky_tint != std::array<float, 3>{1, 1, 1};
  s.haze_active =
      s.haze_manual || s.haze_scale != std::array<float, 3>{1, 1, 1};
  if (automatic && !neutralLight) {
    s.sky_brightness = 1.f - .2f * w;
    s.glow_strength = .55f * w;
    s.anti_brightness = 1.f - .5f * w;
    s.anti_saturation = 1.f - .6f * w;
    s.anti_haze = 1.f - .35f * w;
    const float peak = std::fmax(s.color[0], std::fmax(s.color[1], s.color[2]));
    if (peak > 0)
      for (unsigned i = 0; i < 3; ++i)
        s.glow_color[i] = s.color[i] / peak;
  }
  s.sky_shading = s.sky_active || s.haze_active || s.glow_strength > 0 ||
                  s.sky_brightness != 1 || s.anti_brightness != 1 ||
                  s.anti_haze != 1;
}

inline Settings from_config(const cc_mw3_re::RendererBridgeConfig &cfg) {
  Settings s;
  s.enabled = cfg.sun;
  s.normals = cfg.sun_normals;
  s.azimuth = cfg.sun_azimuth;
  s.elevation = cfg.sun_elevation;
  s.shadows = cfg.sun_shadows;
  if (cfg.lighting == "off" && cfg.geometry != "legacy") {
    s.strength = 0;
    s.ambient = 1;
    s.ambient_color = {1, 1, 1};
  }
  s.normal_strength = s.ground_normal_strength = s.normals ? 1.0f : 0.0f;
  s.weather_enabled = false;
  return s;
}

inline const Settings &static_settings() {
  static const Settings value = {};
  return value;
}

inline const Settings &settings() { return static_settings(); }
// Below this volume scale the inverse transpose is not usable: the object is
// scaled flat, or is very small.
constexpr double smallest_volume_scale = 1e-10;
inline double volume_scale(const std::array<double, 16> &m) {
  return m[0] * (m[5] * m[10] - m[6] * m[9]) -
         m[1] * (m[4] * m[10] - m[6] * m[8]) +
         m[2] * (m[4] * m[9] - m[5] * m[8]);
}
inline bool is_flattened(const std::array<double, 16> &m) {
  return std::abs(volume_scale(m)) < smallest_volume_scale;
}
// Normal rows for a flattened transform. The game's animations may scale an
// object to nothing on any axis, and the original simply draws it (#1203).
// The cofactor matrix is the inverse transpose without its division by the
// volume, so it still points along a flat object's one real normal. Shaders
// normalize the result, so only its direction matters.
inline std::array<float, 12>
flattened_normal_matrix(const std::array<double, 16> &m) {
  const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6],
               g = m[8], h = m[9], i = m[10];
  std::array<double, 9> cofactor{
      e * i - f * h, f * g - d * i, d * h - e * g,
      c * h - b * i, a * i - c * g, b * g - a * h,
      b * f - c * e, c * d - a * f, a * e - b * d};
  const std::array<double, 9> basis{a, b, c, d, e, f, g, h, i};
  double largest_cofactor = 0, largest_basis = 0;
  for (unsigned n = 0; n < 9; ++n) {
    largest_cofactor = std::max(largest_cofactor, std::abs(cofactor[n]));
    largest_basis = std::max(largest_basis, std::abs(basis[n]));
  }
  // Shrunk to a line or a point: it covers no area, so any finite normal does.
  const bool has_no_area =
      !(largest_cofactor > 1e-12 * largest_basis * largest_basis);
  if (has_no_area)
    return {1, 0, 0, float(m[3]), 0, 1, 0, float(m[7]), 0, 0, 1, float(m[11])};
  // A normal lying in the flat plane would become zero, and normalizing zero
  // is not a number. A little of the object's own basis keeps every normal
  // nonzero without visibly turning the real one.
  constexpr double basis_share = 1e-3;
  const double handedness = volume_scale(m) < 0 ? -1.0 : 1.0;
  std::array<double, 9> rows{};
  for (unsigned n = 0; n < 9; ++n)
    rows[n] = handedness * cofactor[n] / largest_cofactor +
              basis_share * basis[n] / largest_basis;
  return {float(rows[0]), float(rows[1]), float(rows[2]), float(m[3]),
          float(rows[3]), float(rows[4]), float(rows[5]), float(m[7]),
          float(rows[6]), float(rows[7]), float(rows[8]), float(m[11])};
}
// Rows of inverse-transpose(local-to-world), padded with translation for std140
// vec4s.
inline std::array<float, 12> normal_matrix(const std::array<double, 16> &m) {
  for (double x : m)
    if (!std::isfinite(x))
      throw std::runtime_error("Nonfinite sun instance transform");
  const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6],
               g = m[8], h = m[9], i = m[10];
  const double det =
      a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (!std::isfinite(det))
    throw std::runtime_error("Nonfinite sun instance transform");
  if (is_flattened(m))
    return flattened_normal_matrix(m);
  std::array<float, 12> out{
      float((e * i - f * h) / det), float((f * g - d * i) / det),
      float((d * h - e * g) / det), float(m[3]),
      float((c * h - b * i) / det), float((a * i - c * g) / det),
      float((b * g - a * h) / det), float(m[7]),
      float((b * f - c * e) / det), float((c * d - a * f) / det),
      float((a * e - b * d) / det), float(m[11])};
  for (float x : out)
    if (!std::isfinite(x))
      throw std::runtime_error("Sun normal transform cannot be represented");
  return out;
}
// Rows of local-to-world with translation; unlike normal_matrix this keeps
// scale.
inline std::array<float, 12> world_matrix(const std::array<double, 16> &m) {
  std::array<float, 12> out{};
  for (unsigned i = 0; i < 12; ++i) {
    out[i] = float(m[i]);
    if (!std::isfinite(out[i]))
      throw std::runtime_error("Sun world transform cannot be represented");
  }
  return out;
}
struct alignas(16) Uniform {
  std::array<float, 12> normal{};
  std::array<float, 4> direction{}, color{}, ambient{};
  std::array<float, 4> projection{}, extra{};
  // Material surface: (roughness, reflectivity, metallic, active) and eye
  // (world xyz, valid); zero values preserve the legacy lighting path.
  std::array<float, 4> surface_parameters{}, surface_eye{};
  // Shadow receivers: true local-to-world rows, world-to-sun-clip rows and
  // (active, world units per texel, depth bias in sun clip, opacity).
  std::array<float, 12> world{}, shadow{};
  std::array<float, 4> shadow_params{};
  // Sky shading: eye (xyz, w=1 active), sky tint, glow (rgb, strength),
  // grade (brightness, anti-sun brightness, anti-sun saturation, glow focus),
  // blend (horizon low, horizon high, anti-sun haze, unused).
  std::array<float, 4> sky_eye{}, sky_tint{}, sky_glow{}, sky_grade{},
      sky_blend{};
  // Optional material-specific water/cloud relief; zero means legacy path.
  std::array<float, 4> detail{}, detail_motion{};
  // Dedicated weather channels; never alias cloud masks, sky flags or water
  // motion.
  std::array<float, 4> weather{},
      weather_fog{}; // wetness, heat haze, dust, lava; density, altitude,
                     // SDR shadow lift, extra SDR shadow lift
  std::array<float, 4> emission_params{};
  std::array<std::array<float, 4>, 32> emission_regions{};
  std::array<float, 4> geometry_fog0{}, geometry_fog1{};
  // Raster tile columns, rows, SSBO word offset and active flag for this draw.
  std::array<std::uint32_t, 4> tiled_lights{};
  // Signed world-height relief, height chart and filter-safe atlas bounds.
  // Separate from surface_parameters so relief never enables the BRDF path.
  std::array<float, 4> pom_params{}, pom_uv{}, pom_atlas{};
  std::array<std::uint32_t, 4> pom_policy{};
  // Appended std140 vec4: ground fill RGB, w = 1 when hemisphere fill is active.
  std::array<float, 4> hemisphere{};
  // Palette offset, word offset of corner indices, active, reserved.
  std::array<std::uint32_t, 4> skin{};
  // Appended std140 vec4 (#997, world rain): wetness, porosity, the rain
  // clock (seconds, wrapped), and w = 1 when the wet layer is on for this draw
  // (2 on a mech, which moves). Zero leaves the draw as before.
  std::array<float, 4> wet{};
  // Appended std140 vec4 (#1293): how far the camera was moved to draw this repeated map block
  // (platform::ProducerView::wrap_offset), xyz in world units; w unused. Zero on the map itself.
  std::array<float, 4> wrap_offset{};
};
static_assert(sizeof(Uniform) == 1120 && alignof(Uniform) == 16);
static_assert(offsetof(Uniform, wet) == 1088);
static_assert(offsetof(Uniform, wrap_offset) == 1104);
static_assert(offsetof(Uniform, pom_params) == 992);
static_assert(offsetof(Uniform, pom_uv) == 1008);
static_assert(offsetof(Uniform, pom_atlas) == 1024);
static_assert(offsetof(Uniform, pom_policy) == 1040);
static_assert(offsetof(Uniform, hemisphere) == 1056);
static_assert(offsetof(Uniform, tiled_lights) == 976);
static_assert(offsetof(Uniform, surface_parameters) == 128);
static_assert(offsetof(Uniform, surface_eye) == 144);
struct Tl {
  std::array<float, 12> camera_world{};
  std::array<float, 6> projection{};
};
// The light that comes from everywhere: the sky's colour when the hemisphere is on.
inline std::array<float, 3> ambient_light(const Settings &s) {
  if (s.hemisphere)
    return {s.hemisphere_sky[0], s.hemisphere_sky[1], s.hemisphere_sky[2]};
  return {s.ambient * s.ambient_color[0], s.ambient * s.ambient_color[1],
          s.ambient * s.ambient_color[2]};
}
inline Uniform uniform(const std::array<float, 12> &normal, const Settings &s) {
  constexpr double radians = 3.14159265358979323846 / 180;
  const double az = s.azimuth * radians, el = s.elevation * radians;
  Uniform u;
  u.normal = normal;
  u.direction = {float(std::cos(el) * std::cos(az)), float(std::sin(el)),
                 float(std::cos(el) * std::sin(az)), s.strength};
  // color[3] stores the light disc angular radius in radians (half of
  // disc_width in degrees) so the shader can test sunColor.w > 0.0.
  u.color = {s.color[0], s.color[1], s.color[2],
             float(s.disc_width * radians * 0.5)};
  const std::array<float, 3> ambient = ambient_light(s);
  u.ambient = {ambient[0], ambient[1], ambient[2], 0.f};
  if (s.hemisphere) {
    u.hemisphere = {s.hemisphere_ground[0], s.hemisphere_ground[1],
                    s.hemisphere_ground[2], 1.f};
  }
  u.extra = {0, s.normal_strength, s.shadow_debug ? 1.f : 0.f, 0};
  u.sky_tint = {s.sky_tint[0], s.sky_tint[1], s.sky_tint[2], s.sky_source};
  u.sky_glow = {s.glow_color[0], s.glow_color[1], s.glow_color[2],
                s.glow_strength};
  u.sky_grade = {s.sky_brightness, s.anti_brightness, s.anti_saturation,
                 s.glow_focus};
  u.sky_blend = {s.horizon_low, s.horizon, s.anti_haze, 0};
  u.weather = {s.rain_wetness, s.heat_shimmer, s.dust_intensity, s.lava_glow};
  u.weather_fog = {s.valley_fog_density, s.valley_fog_altitude,
                   s.sdr_shadow_lift, s.sdr_extra_shadow_lift};
  return u;
}
// Orthographic sun view: x/y span [-range,range] around a centre snapped to
// whole shadow texels (stable as the camera moves), z covers +-4 ranges along
// the light. Rows map world positions to Vulkan clip space with w=1.
struct ShadowView {
  std::array<double, 12> rows{};
  double texel{}, depth_scale{};
};
inline ShadowView shadow_view(const std::array<double, 3> &centre,
                              const Settings &s) {
  constexpr double radians = 3.14159265358979323846 / 180;
  const double az = s.azimuth * radians, el = s.elevation * radians;
  const std::array<double, 3> f{-std::cos(el) * std::cos(az), -std::sin(el),
                                -std::cos(el) * std::sin(az)};
  // right = normalize(cross(+Y, f)); up = cross(f, right). Elevation <= 89 deg.
  std::array<double, 3> r{f[2], 0, -f[0]};
  const double rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
  r = {r[0] / rl, 0, r[2] / rl};
  const std::array<double, 3> u{f[1] * r[2] - f[2] * r[1],
                                f[2] * r[0] - f[0] * r[2],
                                f[0] * r[1] - f[1] * r[0]};
  auto dot = [](const std::array<double, 3> &a,
                const std::array<double, 3> &b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  };
  for (double x : centre)
    if (!std::isfinite(x))
      throw std::runtime_error("Sun shadow centre nonfinite");
  const double range = s.shadow_range, depth = 4 * range,
               texel = 2 * range / s.shadow_size;
  const double cx = std::floor(dot(r, centre) / texel + .5) * texel,
               cy = std::floor(dot(u, centre) / texel + .5) * texel;
  ShadowView v;
  v.texel = texel;
  v.depth_scale = 1 / (2 * depth);
  v.rows = {r[0] / range,       r[1] / range,
            r[2] / range,       -cx / range,
            u[0] / range,       u[1] / range,
            u[2] / range,       -cy / range,
            f[0] / (2 * depth), f[1] / (2 * depth),
            f[2] / (2 * depth), .5 - dot(f, centre) / (2 * depth)};
  return v;
}
// Caster rows: sun clip from model-local positions (shadow view x
// local-to-world).
inline std::array<float, 12> shadow_caster(const ShadowView &v,
                                           const std::array<float, 12> &w) {
  std::array<float, 12> out{};
  for (unsigned i = 0; i < 3; ++i)
    for (unsigned j = 0; j < 4; ++j) {
      double x = j == 3 ? v.rows[i * 4 + 3] : 0;
      for (unsigned k = 0; k < 3; ++k)
        x += v.rows[i * 4 + k] * double(w[k * 4 + j]);
      out[i * 4 + j] = float(x);
      if (!std::isfinite(out[i * 4 + j]))
        throw std::runtime_error(
            "Sun shadow caster transform cannot be represented");
    }
  return out;
}
} // namespace mw34::sun
