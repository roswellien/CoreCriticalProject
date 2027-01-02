#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace cc_mw3_re {

struct RendererBridgeConfig {
  // Platform / Presentation
  bool dxgi_present{true};
  std::string window_mode{"windowed"};
  bool vsync{true};
  bool require_immediate_present{false};
  bool strict_swapchain_readback{false};
  // The player's performance monitor (#1262), off unless the launch asks.
  bool performance_monitor{false};
  std::string present_mode;

  // Output / Resolution
  unsigned world_scale_percent{100};
  unsigned remaster_width{0};
  unsigned remaster_height{0};
  unsigned draw_distance{800};

  // Quality / AA / AF
  std::string antialiasing{"off"};
  std::string anisotropy{"1"};
  unsigned samples_x{1};
  unsigned samples_y{1};
  bool fxaa{false};
  bool lens_flare{false};
  unsigned af_level{1};

  // Geometry / Model / Threading
  std::string geometry{"legacy"};
  bool render_thread{false};
  bool geometry_debug_normals{false};
  bool gpu_models{false};
  bool normal_maps_enabled{false};
  // Opt-in parallax occlusion mapping: 0 = off, 1 = low, 2 = high.
  bool parallax_materials{false};
  unsigned parallax_quality{0};
  bool prepared_cache{true};

  // Lighting / Sun
  std::string lighting{"off"};
  bool sun{false};
  bool sun_normals{false};
  bool sun_shadows{false};
  float sun_azimuth{45.0f};
  float sun_elevation{35.0f};

  // Fixtures / Local Lights / Shadow Atlas
  bool effect_lights{false};
  std::string effect_light_catalog;
  bool mech_headlights{false};
  std::string stock_headlights, headlight_bindings;
  bool fixture_lights{false};
  bool fixture_shadows{false};
  bool fixture_atlas_reuse{true};
  bool fixture_atlas_tracked{false};
  bool fixture_atlas_audit{false};
  bool shadow_batch{false};

  // Optional normal catalogs are captured once per renderer. Runtime lookups
  // must not observe another renderer's later environment changes.
  std::string surface_normal_catalog;
  std::string world_normal_manifest;
  std::vector<std::string> environment_authored_manifests,
      environment_world_manifests;
  bool environment_packs_explicit{false};
  std::string native_material_sidecar;
  std::string native_material_asset_id;
  bool trace_native_bindings{false};

  // Surface Detail
  std::optional<double> detail_fixed_time{std::nullopt};
  bool water_detail{false}, cloud_detail{false};

  // Missile exhaust (#895): on unless the launch turned it off.
  bool missile_exhaust{true};
  // Night Visibility (#1283): how much brighter near-black world pixels become;
  // 1 draws no pass.
  float night_visibility_gain{1.f};
  // Daytime Lighting (#1287): outdoor missions use the daytime profile and
  // interiors get a near-daylight fill.
  bool daytime_lighting{false};
  // World rain (#997): an optional layer, off unless the launch turns it on
  // (the effects pack); off, the original rain is drawn exactly as before.
  bool world_rain{false};
  // Drops on the cockpit glass (#997): only with the world rain and only when
  // the launch asks (--cc-canopy-drops 1).
  bool canopy_drops{false};

  // Enhanced explosions (#1049): nonempty catalog path is the sole opt-in.
  std::string enhanced_explosions_catalog;
  // Explosion flipbook sheets (#939): the folder they are read from, or empty.
  std::string blast_sheets;

  // Temporal
  bool temporal_inputs{false};
  bool temporal_jitter{false};
  // FSR temporal upscaling of the world (#869), from --cc-upscaler fsr or, in
  // development builds, MW34_FSR=1. Implies both settings above;
  // world_scale_percent is the size the world is drawn at.
  bool fsr{false};
  // 0 off to 1 strongest; unset leaves the choice to mw34::fsr::default_sharpness.
  std::optional<float> fsr_sharpness;
  // 3 or 4 forces that FSR generation; unset takes FSR 4 where the GPU supports it.
  std::optional<int> fsr_generation;
  // The player's FSR gives way to ordinary anti-aliasing when it fails. MW34_FSR=1 does not.
  bool fsr_may_fall_back{false};
  std::vector<std::uint64_t> temporal_dump_frames;
  std::string temporal_dump_dir;

  // Diagnostics / Debug (read-only diagnostic env overrides)
  bool vk_validation{false};
  bool seh_log{false};
  bool gpu_profile{false};
  bool cpu_profile{false};
  bool buffer_reserve{true};
  bool buffer_growth_trace{false};
  bool tl_combine{true};
  std::string sky_debug;
  std::string sun_shadow_audit;

  // Playtest report test switches (#521); 0 is off. Each prints a
  // "mw3: test switch" line so a report made with one can't pass for real.
  unsigned test_vram_budget_mb{0};  // MW3_TEST_VRAM_BUDGET_MB: the health budget for device-local heaps
  unsigned test_fail_alloc{0};      // MW3_TEST_FAIL_ALLOC: failed play texture allocations to inject
  bool test_device_lost{false};     // MW3_TEST_DEVICE_LOST: hang the GPU 30 s into the first mission

  static std::vector<std::uint64_t> parse_temporal_dump_frames(std::string_view value) {
    if (value.empty())
      throw std::runtime_error(
          "Invalid MW34_TEMPORAL_DUMP: expected nonempty comma-separated unsigned frame list");
    constexpr std::uint64_t kMaxFrame = (std::numeric_limits<std::uint64_t>::max)();
    std::vector<std::uint64_t> frames;
    std::size_t cursor = 0;
    while (true) {
      const std::size_t segment_begin = cursor;
      while (cursor < value.size() && value[cursor] != ',')
        ++cursor;
      if (segment_begin == cursor)
        throw std::runtime_error(
            "Invalid MW34_TEMPORAL_DUMP: empty frame segment");
      std::uint64_t frame = 0;
      for (std::size_t i = segment_begin; i != cursor; ++i) {
        const char ch = value[i];
        if (ch < '0' || ch > '9')
          throw std::runtime_error(
              "Invalid MW34_TEMPORAL_DUMP: frames must be unsigned decimal integers");
        const std::uint64_t digit = static_cast<std::uint64_t>(ch - '0');
        if (frame > (kMaxFrame - digit) / 10u)
          throw std::runtime_error(
              "Invalid MW34_TEMPORAL_DUMP: frame number overflows uint64");
        frame = frame * 10u + digit;
      }
      frames.push_back(frame);
      if (cursor == value.size())
        break;
      ++cursor;
    }
    return frames;
  }

  static RendererBridgeConfig from_diagnostic_env(bool include_local_lights = true,
                                                   bool include_sun_shadows = true) {
    RendererBridgeConfig cfg;
    auto read_env_bool = [](const char *name, bool fallback) {
      const char *value = std::getenv(name);
      if (!value)
        return fallback;
      if (std::strcmp(value, "0") == 0)
        return false;
      if (std::strcmp(value, "1") == 0)
        return true;
      throw std::runtime_error(
          std::string("Invalid boolean environment value: ") + name);
    };
    if (include_local_lights) {
      cfg.effect_lights = read_env_bool("MW34_EFFECT_LIGHTS", false);
      cfg.mech_headlights = read_env_bool("MW34_MECH_HEADLIGHTS", false);
      if (const char *path = std::getenv("MW34_STOCK_HEADLIGHTS"))
        cfg.stock_headlights = path;
      if (const char *path = std::getenv("MW34_HEADLIGHT_BINDINGS"))
        cfg.headlight_bindings = path;
      cfg.fixture_lights =
          read_env_bool("MW34_FIXTURE_LIGHTS", cfg.effect_lights);
      if (cfg.fixture_lights && !cfg.effect_lights)
        throw std::runtime_error(
            "MW34_FIXTURE_LIGHTS requires MW34_EFFECT_LIGHTS");
      if (const char *path = std::getenv("MW34_EFFECT_LIGHT_CATALOG"))
        cfg.effect_light_catalog = path;
    }
    if (include_sun_shadows)
      cfg.sun_shadows = read_env_bool("MW34_SUN_SHADOWS", false);
    if (const char *path = std::getenv("MW34_NATIVE_MATERIALS"))
      cfg.native_material_sidecar = path;
    if (const char *id = std::getenv("MW34_NATIVE_MATERIAL_ID"))
      cfg.native_material_asset_id = id;
    if (const char *value = std::getenv("MW34_NATIVE_BINDING_TRACE"))
      cfg.trace_native_bindings = std::strcmp(value, "1") == 0;
    if (const char *path = std::getenv("MW34_SURFACE_NORMALS"))
      cfg.surface_normal_catalog = path;
    if (const char *path = std::getenv("MW34_WORLD_NORMALS"))
      cfg.world_normal_manifest = path;
    if (const char *v = std::getenv("MW34_VK_VALIDATION")) {
      cfg.vk_validation = (std::strcmp(v, "1") == 0);
    }
    if (const char *v = std::getenv("MW34_SEH_LOG")) {
      cfg.seh_log = (v != nullptr && *v != '0');
    }
    if (const char *v = std::getenv("MW3_CC_GPU_PROFILE")) {
      cfg.gpu_profile = (std::strcmp(v, "1") == 0);
    }
    if (const char *v = std::getenv("MW3_CC_CPU_PROFILE")) {
      cfg.cpu_profile = (std::strcmp(v, "1") == 0);
    }
    auto read_env_count = [](const char *name) {
      const char *value = std::getenv(name);
      return value ? unsigned(std::strtoul(value, nullptr, 10)) : 0u;
    };
    cfg.test_vram_budget_mb = read_env_count("MW3_TEST_VRAM_BUDGET_MB");
    cfg.test_fail_alloc = read_env_count("MW3_TEST_FAIL_ALLOC");
    cfg.test_device_lost = read_env_count("MW3_TEST_DEVICE_LOST") != 0;
    if (const char *v = std::getenv("MW3_CC_PREPARED_CACHE")) {
      if (std::strcmp(v, "0") == 0)
        cfg.prepared_cache = false;
      else if (std::strcmp(v, "1") == 0)
        cfg.prepared_cache = true;
    }
    if (const char *v = std::getenv("MW34_DETAIL_FIXED_TIME")) {
      char *end = nullptr;
      const double val = std::strtod(v, &end);
      if (end != v && !*end)
        cfg.detail_fixed_time = val;
    }
#ifndef MW3_PACKAGE_BUILD
    cfg.temporal_inputs = read_env_bool("MW34_TEMPORAL_INPUTS", false);
    cfg.temporal_jitter = read_env_bool("MW34_TEMPORAL_JITTER", false);
    cfg.fsr = read_env_bool("MW34_FSR", false);
    if (cfg.fsr)
      cfg.temporal_inputs = cfg.temporal_jitter = true;
    if (const char *sharpness = std::getenv("MW34_FSR_SHARPNESS")) {
      char *end = nullptr;
      const float value = std::strtof(sharpness, &end);
      const bool is_a_number = end != sharpness && *end == '\0';
      if (!cfg.fsr || !is_a_number || !(value >= 0.f) || value > 1.f)
        throw std::runtime_error("MW34_FSR_SHARPNESS requires MW34_FSR and a value from 0 to 1");
      cfg.fsr_sharpness = value;
    }
    if (const char *generation = std::getenv("MW34_FSR_VERSION")) {
      const std::string value = generation;
      if (!cfg.fsr || (value != "3" && value != "4"))
        throw std::runtime_error("MW34_FSR_VERSION requires MW34_FSR and the value 3 or 4");
      cfg.fsr_generation = value == "4" ? 4 : 3;
    }
    if (cfg.temporal_jitter && !cfg.temporal_inputs)
      throw std::runtime_error(
          "MW34_TEMPORAL_JITTER requires MW34_TEMPORAL_INPUTS");
    if (const char *dump_value = std::getenv("MW34_TEMPORAL_DUMP")) {
      cfg.temporal_dump_frames = parse_temporal_dump_frames(dump_value);
      if (!cfg.temporal_inputs)
        throw std::runtime_error(
            "MW34_TEMPORAL_DUMP requires MW34_TEMPORAL_INPUTS");
      if (const char *dir = std::getenv("MW34_TEMPORAL_DUMP_DIR"))
        cfg.temporal_dump_dir = dir;
    }
#endif
    if (const char *v = std::getenv("MW34_BUFFER_RESERVE")) {
      if (std::strcmp(v, "0") == 0)
        cfg.buffer_reserve = false;
      else if (std::strcmp(v, "1") == 0)
        cfg.buffer_reserve = true;
    }
    if (std::getenv("MW34_BUFFER_GROWTH_TRACE")) {
      cfg.buffer_growth_trace = true;
    }
    if (const char *v = std::getenv("MW34_TL_COMBINE")) {
      if (std::strcmp(v, "0") == 0)
        cfg.tl_combine = false;
      else if (std::strcmp(v, "1") == 0)
        cfg.tl_combine = true;
    }
    if (const char *v = std::getenv("MW34_SKY_DEBUG")) {
      cfg.sky_debug = v;
    }
    if (const char *v = std::getenv("MW34_SUN_SHADOW_AUDIT")) {
      cfg.sun_shadow_audit = v;
    }
    return cfg;
  }
};

} // namespace cc_mw3_re
