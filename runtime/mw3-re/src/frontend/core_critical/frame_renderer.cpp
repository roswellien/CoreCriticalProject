#include "frame_renderer.hpp"
#include "crt/msvc_rand.h"
#include "frontend/sdl/cpu_interval.h"
#include "frontend/sdl/log.h"
#include "frontend/sdl/sun_test_option.h"
#include "gamez/zclass/cls_zbd.h"
#include "gamez/zclass/class.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/interp.h"
#include "mech3/mech.h"
#include "gamez/zclass/visual_distance.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_fogcalc.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zutil/zutl_path.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "gamez/zrender/zrndr_flare.h"
#include "native_staging_budget.hpp"
#include "prepared_draw.hpp"
#include "prepared_draw_cache.hpp"
#include "prepared_models.hpp"
#include "scenery_placeholder.hpp"
#include "render_worker.hpp"
#include "thor_shot.hpp"

#include "frontend/sdl/arena_benchmark.h"
#include "renderer/campaign_sun_settings.hpp"
#include "renderer/kept_pixels.hpp"
#include "renderer/terrain_albedo.hpp"
#include "renderer/effect_light_observations.hpp"
#include "renderer/flame_brightness.hpp"
#include "renderer/night_visibility.hpp"
#include "renderer/lens_flare.hpp"
#include "renderer/missile_exhaust.hpp"
#include "renderer/blast_tracker.hpp"
#include "renderer/blast_sheet_images.hpp"
#include "renderer/world_rain.hpp"
#include "renderer/soft_sprite_edges.hpp"
#include "renderer/effect_lighting_stage.inc"
#include "renderer/geometry/reference.hpp"
#include "renderer/geometry/terrain_detail.hpp"
#include "renderer/headlight_original_binding.hpp"
#include "renderer/headlight_spotlight.hpp"
#include "renderer/material_normals.hpp"
#include "renderer/mech_headlights.hpp"
#include "renderer/resource_timing.hpp"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zmodel/gmod_const.h"
#include "renderer/native_surface_identity.hpp"
#include "renderer/native_fixture_sources.hpp"
#include "renderer/fixture_observation_emission.hpp"
#include "platform/float_state.hpp"
#include "platform/loading.hpp"
#include "platform/render3d.h"
#include "platform/prepared_visuals.h"
#include "platform/rgb565.hpp"
#include "platform/sha256.hpp"
#include "renderer/surface_detail_bindings.hpp"
#include <filesystem>
#include <functional>
#include <fstream>

namespace mw34::materials {
void set_active_surface_key(const SurfaceKey &key);
void clear_active_surface_key();
bool get_active_surface_key(SurfaceKey *out);
} // namespace mw34::materials

#include "frontend/sdl/sdl_child.h"
#include "platform/wsi_surface.hpp"
#include "platform/wsi_win32_dxgi.hpp"
#include "vk_scene.hpp"
#include <SDL3/SDL_vulkan.h>

#undef DrawState // Win32's DrawState macro conflicts with platform::DrawState.

#include <algorithm>
#include <cctype>
#include <optional>
#include <array>
#include <atomic>
#include <cfenv>
#include <charconv>
#include <cstdarg>
#include <cmath>
#include <map>
#include <chrono>
#include <unordered_set>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <future>
#include <limits>
#include <stdexcept>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cc_mw3_re {
namespace {

namespace vk = mw34::vkscene;
using ::platform::DrawState;
using ::platform::Primitive;
using ::platform::TLVertex;

// Wall durations on the calling CPU thread, including waits inside the measured
// operation. Disabled intervals do not read a clock or change rendering inputs.
using sdlfe::cpu_profile_requested;
using sdlfe::CpuInterval;

using VisualFloatScope = ::platform::FloatStateScope;

std::atomic<std::size_t> &active_camera_history_renderers() {
  static std::atomic<std::size_t> count{0};
  return count;
}

class CameraHistoryEnableScope {
public:
  explicit CameraHistoryEnableScope(bool enable) {
    if (enable) {
      active_ = true;
      if (active_camera_history_renderers().fetch_add(1) == 0)
        zcls::interp::set_camera_history_enabled(true);
    }
  }
  ~CameraHistoryEnableScope() {
    if (active_ && active_camera_history_renderers().fetch_sub(1) == 1)
      zcls::interp::set_camera_history_enabled(false);
  }
  CameraHistoryEnableScope(const CameraHistoryEnableScope &) = delete;
  CameraHistoryEnableScope &operator=(const CameraHistoryEnableScope &) = delete;

private:
  bool active_{};
};


// One process-local, opt-in run. Fixed storage prevents diagnostic tracking or
// formatting from growing with scene size. It owns no native source pointers.
struct FixtureTraceRecord {
  std::array<char, 8192> bytes{};
  std::size_t size{};
  bool valid{true};
  void append(const char* format, ...) {
    if(!valid) return;
    va_list arguments;
    va_start(arguments,format);
    const int count=std::vsnprintf(bytes.data()+size,bytes.size()-size,format,arguments);
    va_end(arguments);
    if(count<0 || std::size_t(count)>=bytes.size()-size) { valid=false; return; }
    size+=std::size_t(count);
  }
  void quoted(const char* data,std::size_t count,std::size_t limit=192) {
    if(!data) { append("null"); return; }
    append("\"");
    for(std::size_t index=0;index<std::min(count,limit);++index) {
      const unsigned char value=static_cast<unsigned char>(data[index]);
      if(value=='\"' || value=='\\') append("\\%c",value);
      else if(value<32 || value>126) append("\\u%04x",unsigned(value));
      else append("%c",value);
    }
    append("\"");
  }
  void text(const char* field,const char* data,std::size_t count,std::size_t limit=192) {
    append(",\"%s\":",field);
    quoted(data,count,limit);
    if(data && count>limit) append(",\"%s_truncated\":true",field);
  }
  void text(const char* field,const std::string& value,std::size_t limit=192) {
    text(field,value.empty() ? nullptr : value.data(),value.size(),limit);
  }
  void hash(const char* field,std::uint64_t value) {
    append(",\"%s\":\"%016llx\"",field,(unsigned long long)value);
  }
  void scalar(float value) {
    if(!std::isfinite(value)) { append("null"); return; }
    char storage[48];
    const auto result=std::to_chars(storage,storage+sizeof storage,value,
        std::chars_format::general,std::numeric_limits<float>::max_digits10);
    if(result.ec!=std::errc{}) { append("null"); return; }
    append("%.*s",int(result.ptr-storage),storage);
  }
  void floats(const char* field,const float* values,std::size_t count,bool available) {
    append(",\"%s\":",field);
    if(!available) { append("null"); return; }
    append("[");
    for(std::size_t index=0;index<count;++index) {
      if(index) append(",");
      scalar(values[index]);
    }
    append("]");
  }
  void key(const char* field,const mw34::materials::SurfaceKey* value) {
    append(",\"%s\":",field);
    if(!value || !value->width || !value->height || !value->hash) { append("null"); return; }
    append("{\"width\":%u,\"height\":%u,\"format\":%u,\"hash\":\"%016llx\"}",
        value->width,value->height,value->format,(unsigned long long)value->hash);
  }
};
std::uint64_t fixture_trace_hash(const void* data,std::size_t bytes,
                               std::uint64_t value=0xcbf29ce484222325ULL) {
  const auto* source=static_cast<const unsigned char*>(data);
  for(std::size_t index=0;index<bytes;++index) value=(value^source[index])*0x100000001b3ULL;
  return value;
}
struct FixtureTraceRun {
  static constexpr std::size_t maximum_records=1024,maximum_observations=4096,maximum_bytes=512*1024,summary_reserve=512;
  const bool enabled=[] {
    const auto* value=std::getenv("MW34_TRACE_FIXTURE_SOURCES");
    return value && std::strcmp(value,"1")==0;
  }();
  std::array<std::uint64_t,maximum_records> seen{};
  std::size_t records{},observations{},bytes{},duplicates{},oversized{};
  bool stopped{},summarized{},native_control{};
  bool open() const { return enabled && !stopped; }
  bool claim() {
    if(!open()) return false;
    if(observations==maximum_observations) { stopped=true; finish("observation_limit"); return false; }
    ++observations;
    return true;
  }
  void finish(const char* reason) {
    if(!enabled || summarized) return;
    summarized=true;
    char storage[summary_reserve];
    const int length=std::snprintf(storage,sizeof storage,
        "[NATIVE_FIXTURE_SOURCE] {\"schema\":\"mw34.fixture-source.v1\",\"type\":\"summary\","
        "\"reason\":\"%s\",\"records\":%zu,\"bytes_before_summary\":%zu,\"duplicates\":%zu,"
        "\"oversized\":%zu,\"observations\":%zu,\"record_limit\":%zu,"
        "\"observation_limit\":%zu,\"byte_limit\":%zu,\"native_control\":%s}\n",
        reason,records,bytes,duplicates,oversized,observations,maximum_records,maximum_observations,maximum_bytes,
        native_control ? "true":"false");
    if(length>0 && std::size_t(length)<sizeof storage && std::size_t(length)<=maximum_bytes-bytes)
      bytes+=std::fwrite(storage,1,std::size_t(length),stderr);
  }
  void submit(FixtureTraceRecord& record) {
    if(!open()) return;
    if(!record.valid) { ++oversized; stopped=true; finish("record_buffer_limit"); return; }
    const auto signature=fixture_trace_hash(record.bytes.data(),record.size);
    if(std::find(seen.begin(),seen.begin()+records,signature)!=seen.begin()+records) {
      ++duplicates;
      if(observations==maximum_observations) { stopped=true; finish("observation_limit"); }
      return;
    }
    const auto length=record.size+1;
    if(records==maximum_records || length>maximum_bytes-summary_reserve-bytes) {
      stopped=true;
      finish(records==maximum_records ? "record_limit" : "byte_limit");
      return;
    }
    // Share stderr's FILE lock with native renderer diagnostics. A separate
    // buffered stdout stream can split a JSON line around their writes even
    // when both OS handles ultimately target the same merged log file.
    record.bytes[record.size++]='\n';
    const auto written=std::fwrite(record.bytes.data(),1,record.size,stderr);
    bytes+=written;
    if(written!=record.size) {
      stopped=true;
      finish("diagnostic_write_error");
      return;
    }
    seen[records++]=signature;
    if(records==maximum_records) { stopped=true; finish("record_limit"); }
    else if(observations==maximum_observations) { stopped=true; finish("observation_limit"); }
  }
  ~FixtureTraceRun() {
    if(!enabled || summarized) return;
    try { VisualFloatScope preserve; finish("process_exit"); } catch(...) {}
  }
};
FixtureTraceRun& fixture_trace_run() {
  static FixtureTraceRun state;
  return state;
}

// FSR is the anti-aliasing: a second filter would blur its picture or double its work.
sdlfe::CoreCriticalQuality quality_with_upscaler(sdlfe::CoreCriticalQuality quality,
                                                 const sdlfe::CoreCriticalAssets &assets) {
  if (assets.upscaler == "fsr")
    quality.antialiasing = "off";
  return quality;
}

// AMD's render sizes, in percent of each output dimension.
unsigned upscale_mode_percent(const std::string &mode) {
  if (mode == "native")
    return 100;
  if (mode == "quality")
    return 67;
  if (mode == "balanced")
    return 59;
  if (mode == "performance")
    return 50;
  throw std::runtime_error(
      "--cc-upscale-mode supports native, quality, balanced or performance");
}

// The player's upscaler choice (--cc-upscaler). Runs after the development controls, which a
// package build has cleared.
void configure_upscaler(RendererBridgeConfig &config, const sdlfe::CoreCriticalAssets &assets) {
  if (assets.upscaler == "off")
    return;
  if (assets.upscaler != "fsr")
    throw std::runtime_error("--cc-upscaler supports off or fsr");
  if (assets.benchmark_run)
    throw std::runtime_error("Benchmark requires --cc-upscaler off");
  if (assets.world_scale_percent != 100)
    throw std::runtime_error("--cc-upscale-mode already chooses the size --cc-world-scale sets");
  config.fsr = config.temporal_inputs = config.temporal_jitter = true;
  config.world_scale_percent = upscale_mode_percent(assets.upscale_mode);
  if (assets.upscale_sharpness)
    config.fsr_sharpness = *assets.upscale_sharpness;
  if (assets.fsr3_only)
    config.fsr_generation = 3;
  config.fsr_may_fall_back = true;
}

vk::Renderer::Quality parse_quality(const sdlfe::CoreCriticalQuality &quality) {
  vk::Renderer::Quality result{1, 1, 1, false};
  if (quality.antialiasing == "fxaa")
    result.fxaa = true;
  else if (quality.antialiasing == "ssaa2")
    result.samples_x = 2;
  else if (quality.antialiasing == "ssaa4")
    result.samples_x = result.samples_y = 2;
  else if (quality.antialiasing != "off")
    throw std::runtime_error("--cc-aa supports off, fxaa, ssaa2 or ssaa4");
  if (quality.anisotropy != "1" && quality.anisotropy != "2" &&
      quality.anisotropy != "4" && quality.anisotropy != "8" &&
      quality.anisotropy != "16")
    throw std::runtime_error("--cc-af supports 1, 2, 4, 8 or 16");
  result.anisotropy = unsigned(std::stoi(quality.anisotropy));
  return result;
}

mw34::sun::Settings parse_lighting(const sdlfe::CoreCriticalAssets &options) {
  mw34::sun::Settings result;
  if (options.lighting != "off" && options.lighting != "flat" &&
      options.lighting != "normal")
    throw std::runtime_error("--cc-lighting supports off, flat or normal");
  auto number = [](const std::string &text, float low, float high) {
    char *end = nullptr;
    const float value = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || *end || !std::isfinite(value) || value < low ||
        value > high)
      throw std::runtime_error(
          "Invalid --cc-sun angle (azimuth -360..360, elevation 1..89)");
    return value;
  };
  result.azimuth = number(options.sun_azimuth, -360, 360);
  result.elevation = number(options.sun_elevation, 1, 89);
  result.enabled = options.lighting != "off" || options.geometry != "legacy";
  const auto diagnostic_config =
      cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(
          false, !options.sun_shadows_explicit);
  result.shadows = options.sun_shadows_explicit
                       ? options.sun_shadows
                       : diagnostic_config.sun_shadows;
  if (options.lighting == "off")
    result.shadows = false;
  if (options.lighting == "off" && options.geometry != "legacy") {
    result.strength = 0;
    result.ambient = 1;
    result.ambient_color = {1, 1, 1};
  }
  result.normals = options.lighting == "normal";
  // #771: mechs use the chosen level; world and terrain keep the full strength.
  result.normal_strength =
      result.normals ? mw34::sun::mech_normal_strength(options.mech_normals) : 0.f;
  result.ground_normal_strength = result.normals ? 1.f : 0.f;
  // Native sky/weather/shadow production is not part of prepared-model
  // lighting.
  result.weather_enabled = false;
  return result;
}

mw34::sun::TestOverride parse_sun_test(const sdlfe::CoreCriticalAssets &options) {
  if (!options.sun_test_explicit)
    return {};
  const auto parsed = sdlfe::parse_sun_test_values(
      {options.sun_test_strength, options.sun_test_ambient, options.sun_test_disc_degrees});
  if (!parsed)
    throw std::runtime_error(sdlfe::sun_test_usage);
  return {true, parsed->strength, parsed->ambient, parsed->disc_degrees};
}

vk::Renderer::WindowSurface
sdl_surface(SDL_Window *window,
            const std::shared_ptr<cc_mw3_re::platform::SdlWindowStateTracker>
                &tracker) {
  vk::Renderer::WindowSurface source;
  source.extensions = cc_mw3_re::platform::get_instance_extensions();
  source.create = [window](VkInstance instance) {
    return cc_mw3_re::platform::create_surface(window, instance);
  };
  source.destroy = [](VkInstance instance, VkSurfaceKHR surface) {
    cc_mw3_re::platform::destroy_surface(instance, surface);
  };
  source.is_visible = [tracker](cc_mw3_re::platform::NativeWindowHandle w) {
    if (!w)
      return false;
    if (tracker) {
      if (tracker->is_owner_thread()) {
        tracker->sample_owner();
        return tracker->current_state().visible;
      }
      return tracker->worker_visible();
    }
    return true;
  };
  source.get_drawable_size =
      [tracker](cc_mw3_re::platform::NativeWindowHandle w, long *width,
                long *height) {
        if (!w) {
          if (width)
            *width = 0;
          if (height)
            *height = 0;
          return;
        }
        if (tracker) {
          if (tracker->is_owner_thread()) {
            tracker->sample_owner();
            const auto &state = tracker->current_state();
            if (width)
              *width = state.drawable_width;
            if (height)
              *height = state.drawable_height;
          } else {
            const auto state = tracker->worker_state();
            if (width)
              *width = state.drawable_width;
            if (height)
              *height = state.drawable_height;
          }
          return;
        }
        if (width)
          *width = 0;
        if (height)
          *height = 0;
      };
  return source;
}

constexpr unsigned no_binding = std::numeric_limits<unsigned>::max();

// Snapshot accounting survives any deferred packet retained past its producer.
struct SortedTextureMemory {
  std::atomic<std::size_t> live{}, peak{};
};
struct SortedTextureSnapshot : vk::TextureRef {
  mw34::texture_staging::KeptPixels kept;
  std::shared_ptr<SortedTextureMemory> memory;
  std::size_t bytes{};
  void account(const std::shared_ptr<SortedTextureMemory> &owner) {
    memory = owner;
    bytes = kept.bytes() + pixels.capacity() * sizeof(std::uint16_t);
    const auto total = memory->live.fetch_add(bytes) + bytes;
    auto peak = memory->peak.load();
    while (peak < total && !memory->peak.compare_exchange_weak(peak, total)) {}
  }
  ~SortedTextureSnapshot() {
    if (memory)
      memory->live.fetch_sub(bytes);
  }
};

// What the material catalogs answered for one texture (#1326). Every world surface asks
// each frame, and the answer only changes with the facts listed first or with the catalogs
// themselves, so it is kept with the texture until then (see remembered_surface and
// forget_surface_answers).
struct SurfaceAnswers {
  std::uint64_t texture_version{};
  std::uint64_t group_epoch{};
  mw34::materials::SurfaceKey key{};

  bool normal_known{};
  int normal_index{-1};

  // The relief of a region's material catalog also depends on the region and the world.
  bool height_known{};
  std::uint64_t region_generation{};
  std::uint64_t world_epoch{};
  std::shared_ptr<const mw34::materials::HeightBinding> height;
};

struct Texture {
  unsigned width{}, height{};
  std::uint64_t version{};
  unsigned scene_index = no_binding;
  unsigned sharp_index = no_binding;
  bool held_copy{};
  const ::platform::prepared::Image *replacement{};
  unsigned source_width{}, source_height{};
  // What to send the graphics card. Exactly one source is used (#1277): the
  // prepared image or normal map a loaded model owns for this renderer's whole
  // life, a world normal map that can be read from its pack again, or `pixels`.
  const ::platform::prepared::Image *prepared_image{};
  const ::platform::prepared::NormalImage *prepared_normal{};
  int world_normal = -1;
  // The card has already lost this world normal map once, so it is kept in
  // `pixels` from now on instead of being read from disk every time.
  bool world_normal_reloaded{};
  mw34::texture_staging::KeptPixels pixels;
  // Whether the slot holds a texture; a released slot has no source at all.
  bool has_content() const {
    return prepared_image || prepared_normal || world_normal >= 0 || !pixels.empty();
  }
  // Retain one immutable version across frames; queued packets keep old versions.
  std::shared_ptr<const SortedTextureSnapshot> sorted_model_pixels;
  std::string name;
  mw34::materials::SurfaceKey surface_key{};
  std::optional<mw34::materials::SurfaceKey> fixture_visual_key;
  std::uint64_t group_load_epoch{0};
  SurfaceAnswers surface_answers;
  // Both caches describe the same published content or material catalog.
  void forget_derived_bindings() {
    surface_answers = {};
    sorted_model_pixels.reset();
  }
  // What the texture holds; set when the slot is allocated and sent with every
  // upload, so the renderer can count memory by it and pick a storage format (#518).
  vk::TextureSource source{vk::TextureSource::guest};
  // The 16-bit format `pixels` was widened from, exactly (#518; content_pack16).
  mw34::texture_staging::Pack16 pack16{mw34::texture_staging::Pack16::none};
};

// The 16-bit format a texture's current texels were widened from, exactly
// (#518), from what made them. The game's own decode names it in the upload
// key (format 1 RGB565, 2 ARGB1555, 3 ARGB4444). A pack replacement is RGB565
// widened by image_pixels with the game texture's alpha, so it is exact only
// where that texture was opaque (key format 1). No key, or a kind that
// may not be narrowed, means none.
mw34::texture_staging::Pack16 content_pack16(const Texture &entry,
                                             const mw34::materials::SurfaceKey &key) {
  using mw34::texture_staging::Pack16;
  if (!mw34::texture_staging::may_pack16(entry.source))
    return Pack16::none;
  if (entry.replacement)
    return key.format == 1 ? Pack16::r5g6b5 : Pack16::none;
  return mw34::texture_staging::pack16_for_upload_format(key.format);
}

std::vector<uint32_t> image_pixels(const ::platform::prepared::Image &image,
                                   const uint8_t *source = nullptr,
                                   unsigned source_width = 0,
                                   unsigned source_height = 0) {
  std::vector<uint32_t> pixels(image.pixels.size());
  for (unsigned y = 0; y < image.height; ++y)
    for (unsigned x = 0; x < image.width; ++x) {
      const auto value = image.pixels[std::size_t(y) * image.width + x];
      unsigned alpha = 255;
      if (source) {
        const auto sx = std::min(source_width - 1,
                                 unsigned((uint64_t(x) * 2 + 1) * source_width /
                                          (uint64_t(image.width) * 2)));
        const auto sy = std::min(
            source_height - 1, unsigned((uint64_t(y) * 2 + 1) * source_height /
                                        (uint64_t(image.height) * 2)));
        alpha = source[(std::size_t(sy) * source_width + sx) * 4 + 3];
      }
      // The shared widening: the renderer stores these texels back at 16 bits
      // (#518), which only works for the rounding platform/rgb565.hpp defines.
      pixels[std::size_t(y) * image.width + x] =
          alpha == 0 ? 0 : ::platform::rgb565::to_rgba8(value, alpha);
    }
  return pixels;
}

// Ours (#1003, #1011): the draw-only terrain meshes as sun shadow sources. The
// loading thread cuts each mesh into 40 m tiles (cc::geometry::shadow_tiles);
// the renderer makes casters from them only once the mesh matches the game's
// model in the current world, which is known once the model has been drawn
// (looked up) at least once, so the casters and their video memory exist only
// for the operation being played even when every operation's sidecar is
// given.
std::vector<vk::Renderer::TerrainShadowSource> terrain_shadow_sources(
    const cc::geometry::TerrainDetail &detail) {
  std::vector<vk::Renderer::TerrainShadowSource> sources;
  for (const auto &slot : detail.slots()) {
    vk::Renderer::TerrainShadowSource source;
    source.slot = slot;
    sources.push_back(std::move(source));
  }
  return sources;
}

cc::geometry::TerrainDetail load_terrain_detail(const std::vector<std::string> &paths) {
  if (paths.empty())
    return {};
  auto detail = cc::geometry::TerrainDetail::load(
      paths, [](bool error, const std::string &message) {
        if (error)
          MW3_LOG(E, "[TERRAIN-DETAIL] %s\n", message.c_str());
        else
          MW3_LOG(I, "[TERRAIN-DETAIL] %s\n", message.c_str());
      });
  for (const auto &path : paths)
    MW3_LOG(I, "[TERRAIN-DETAIL] checked sidecar %s\n", path.c_str());
  MW3_LOG(I, "[TERRAIN-DETAIL] %zu refined terrain models in %zu sidecars; meshes load "
             "on their own thread when their operation's world loads\n",
          detail.model_count(), detail.file_count());
  return detail;
}

cc::geometry::Mode parse_geometry(const std::string &mode) {
  if (mode == "legacy")
    return cc::geometry::Mode::legacy;
  if (mode == "partial")
    return cc::geometry::Mode::partial;
  if (mode == "gpu")
    return cc::geometry::Mode::gpu;
  if (mode == "cpu-reference")
    return cc::geometry::Mode::cpu_reference;
  throw std::runtime_error(
      "--cc-geometry supports legacy, partial, gpu or cpu-reference");
}

#ifndef MW3_PACKAGE_BUILD
// Development-only bounded optional-upload cap and zoom VRAM stress stats (#1077).
// Never persisted to settings and never active in package builds.
std::uint64_t parse_dev_zoom_cap_bytes() {
  const auto parsed = vk::parse_zoom_cap_mib(std::getenv("MW3_TEST_ZOOM_CAP_MIB"));
  if (!parsed.valid)
    throw std::runtime_error(
        "Invalid MW3_TEST_ZOOM_CAP_MIB (expected integer 1..1048576)");
  return parsed.bytes;
}
bool parse_dev_zoom_stats_enabled() {
  const char *value = std::getenv("MW3_TEST_ZOOM_STATS");
  if (!value)
    return false;
  if (std::strcmp(value, "0") == 0)
    return false;
  if (std::strcmp(value, "1") == 0)
    return true;
  throw std::runtime_error("Invalid MW3_TEST_ZOOM_STATS (expected 0 or 1)");
}
#endif

class FrameRenderer;
} // namespace

struct RigidCaptureSeal {
  private:
    friend FrameRenderer;
    static std::shared_ptr<const CapturedNativeRigid> seal(
        std::shared_ptr<const cc::geometry::Resource> resource,
        std::vector<CapturedNativeRigidRange> ranges,
        std::weak_ptr<const int> renderer_owner,
        std::uint64_t world_source_epoch,
        std::uint64_t group_load_epoch) {
      return std::shared_ptr<const CapturedNativeRigid>(new CapturedNativeRigid(
          std::move(resource), std::move(ranges), std::move(renderer_owner),
          world_source_epoch, group_load_epoch));
    }
};

namespace {

class FrameRenderer final : public VulkanFrameRenderer {
public:
  static std::size_t cpu_primitive_slot(Primitive primitive) noexcept {
    if (primitive == Primitive::kPoints)
      return 0;
    if (primitive == Primitive::kStrip)
      return 1;
    return 2;
  }

  explicit FrameRenderer(SDL_Window *window, sdlfe::RendererBackend backend,
                         const sdlfe::CoreCriticalQuality &quality,
                         const sdlfe::CoreCriticalAssets &assets,
                         std::size_t local_staging_budget = staging::native_budget_bytes)
      : window_(window),
        window_state_tracker_(
            backend == sdlfe::RendererBackend::core_critical_wsi
                ? std::make_shared<cc_mw3_re::platform::SdlWindowStateTracker>(window)
                : nullptr),
        native_window_(backend == sdlfe::RendererBackend::core_critical_wsi
                           ? cc_mw3_re::platform::get_window_native_handle(window)
                           : static_cast<cc_mw3_re::platform::NativeWindowHandle>(
                                 cc_mw3_re::platform::get_window_hwnd(window))),
        hwnd_(cc_mw3_re::platform::get_window_hwnd(window)),
        native_wsi_(backend == sdlfe::RendererBackend::core_critical_wsi),
        quality_(parse_quality(quality_with_upscaler(quality, assets))),
        lighting_(parse_lighting(assets)),
        base_lighting_(lighting_), campaign_enabled_(assets.lighting != "off"),
        display_mode_(assets.display_mode),
        sun_explicit_(assets.sun_explicit),
        sun_test_(parse_sun_test(assets)),
        hemisphere_requested_(assets.hemisphere),
        hemisphere_sky_gain_(assets.hemisphere_sky_gain),
        hemisphere_ground_gain_(assets.hemisphere_ground_gain),
        environment_(assets.environment),
        bridge_config_(configure_bridge(backend, quality, assets)),
        benchmark_run_(assets.benchmark_run),
        camera_history_scope_(std::in_place, bridge_config_.temporal_inputs && !benchmark_run_),
        prepared_(sanitize_prepared_assets(assets), assets.materials),
        geometry_mode_(parse_geometry(assets.geometry)),
        geometry_debug_(assets.geometry_debug_normals),
        terrain_detail_(load_terrain_detail(assets.terrain_detail)),
        prepared_cache_enabled_(bridge_config_.prepared_cache),
        local_staging_budget_(local_staging_budget) {
    if (!local_staging_budget_ || local_staging_budget_ > staging::native_budget_bytes)
      throw std::invalid_argument("Invalid local light staging budget");
    if (geometry_debug_ && geometry_mode_ == cc::geometry::Mode::legacy)
      throw std::runtime_error(
          "Geometry normal debug requires an explicit geometry mode");
    if (geometry_mode_ != cc::geometry::Mode::legacy) {
      // Fixed producer names are admitted before any draws, including their
      // indexed counter storage. Effect-heavy frames must not intern strings.
      for (std::size_t index = 1; index < cc::geometry::kCpuReasonCount; ++index) {
        const auto reason = static_cast<cc::geometry::CpuReason>(index);
        for (auto primitive : {Primitive::kPoints, Primitive::kStrip, Primitive::kFan})
          cpu_static_names_[index][cpu_primitive_slot(primitive)] =
              cpu_census_.intern_static_name(
                  ::platform::fallback_cpu_draw_name(reason, primitive));
      }
    }
    if (!native_wsi_ && !hwnd_) {
      throw std::runtime_error(
          "Direct3D presentation requires a Win32 window handle");
    }
    if (backend == sdlfe::RendererBackend::sdl)
      throw std::runtime_error(
          "The Core Critical factory requires a Vulkan backend");
    // Admit catalog paths and headers before native mission callbacks start.
    // World pixel payloads remain lazy; failures here reach the window's normal
    // initialization error boundary instead of unwinding legacy game loaders.
    if (lighting_.normals || bridge_config_.water_detail ||
        bridge_config_.cloud_detail)
      surface_normals_load();
    local_lights_load();
#ifndef MW3_PACKAGE_BUILD
    if (dev_zoom_cap_bytes_)
      MW3_LOG(I, "mw3: test switch MW3_TEST_ZOOM_CAP_MIB=%llu\n",
              (unsigned long long)(dev_zoom_cap_bytes_ / (1024ULL * 1024ULL)));
    if (dev_zoom_stats_enabled_)
      MW3_LOG(I, "mw3: test switch MW3_TEST_ZOOM_STATS=1\n");
#endif
    if (assets.upscaler != "off") {
      auto without_upscaler = assets;
      without_upscaler.upscaler = "off";
      without_upscaler_ = WithoutUpscaler{parse_quality(quality),
                                          configure_bridge(backend, quality, without_upscaler)};
    }
    initialize_renderer();
    if (assets.render_thread) {
      constexpr std::size_t kMaxJobs = 16; // Room for one typical gameplay frame avoids producer blocking partway through the frame
      worker_ = std::make_unique<RenderWorker>(kMaxJobs, staging::native_budget_bytes, [] {
        // Process only synchronous window messages, without consuming
        // input or reentering the game. DXGI may send one while waiting.
        cc_mw3_re::platform::pump_presentation_messages();
      });
      MW3_LOG(I,
                   "Core Critical render worker: enabled (%zu jobs, 1024 MiB)\n", kMaxJobs);
      choose_scene_overlap();
    }
    std::vector<zcls::ZbdSourceRequest> requests;
    const auto groups = ::platform::prepared::collect_material_target_sources(
        environment_.get(),
        bridge_config_.parallax_materials && lighting_.normals);
    requests.reserve(groups.size());
    for (const auto &group : groups) {
      zcls::ZbdSourceRequest request;
      request.member = group.member;
      request.sha256 = group.sha256;
      request.bytes = group.bytes;
      request.model_slots.insert(group.model_slots.begin(),
                                 group.model_slots.end());
      requests.push_back(std::move(request));
    }
    if (scenery_placeholder_enabled_) {
      auto scenery = scenery_placeholder::source_request();
      const auto existing = std::find_if(requests.begin(), requests.end(), [&](const auto &request) {
        return request.member == scenery.member;
      });
      if (existing == requests.end()) {
        requests.push_back(std::move(scenery));
      } else if (existing->sha256 == scenery.sha256 && existing->bytes == scenery.bytes) {
        existing->model_slots.insert(scenery.model_slots.begin(), scenery.model_slots.end());
      } else {
        MW3_LOG(W, "[SCENERY_PLACEHOLDER] existing c1 archive pin conflicts; using stock scenery\n");
      }
    }
    observation_session_ = zcls::observe_zbd_sources(std::move(requests));
    // The callback looks up the bound receiver at the call site. A renderer
    // being constructed or retired cannot intercept another receiver's frame.
    blast_sheet_textures_.fill(-1);
    start_blast_sheet_decode();
    log_blast_state_if_changed();
    zrndr::flare_hooks().world = [](const ::platform::ProducerView &view,
                                   int32_t first, int32_t end) {
      if (auto *renderer = dynamic_cast<FrameRenderer *>(zvid::render3d()))
        renderer->remember_lens_flare_view(view, first, end);
    };
    zrndr::flare_hooks().host_active = [] {
      return dynamic_cast<FrameRenderer *>(zvid::render3d()) != nullptr;
    };
    zrndr::flare_hooks().frame = [] {
      if (auto *renderer = dynamic_cast<FrameRenderer *>(zvid::render3d()))
        renderer->draw_pending_lens_flares();
    };
    if (assets.thor_socket) thor_shot_observer_.emplace(prepared_);
  }

  bool ok() const override { return true; }
  void attach_editor(sdlfe::EditorUiSource* source) override {
    require_editor_producer();
    if (source == editor_source_) return;
    detach_editor();
    editor_source_ = source;
  }
  void detach_editor() override {
    require_editor_producer();
    if (!editor_source_ && !editor_present_active_) return;

    // A failed worker makes drain() rethrow its stored exception. Still retire
    // the editor while its borrowed CPU owner and Vulkan context are alive.
    std::exception_ptr failure;
    try {
      drain(); // Completes retained light packets, then joins all renderer jobs.
    } catch (...) {
      failure = std::current_exception();
    }
    try {
      if (renderer_)
        renderer_->detach_editor();
    } catch (...) {
      if (!failure)
        failure = std::current_exception();
    }
    editor_present_active_ = false;
    editor_source_ = nullptr;
    if (failure) {
      try {
        std::rethrow_exception(failure);
      } catch (const std::exception &error) {
        MW3_LOG(W, "Core editor best-effort detach: %s\n", error.what());
      } catch (...) {
        MW3_LOG(W, "Core editor best-effort detach: non-standard exception\n");
      }
      std::fflush(stderr);
    }
  }
  std::uint64_t presentation_count() const override {
    if (worker_)
      worker_->drain();
    return presented_frames_.load();
  }
  void benchmark_load() override {
    drain();
    retire_memory_pressure(renderer_->memory_pressure);
    renderer_->memory_pressure = {};
  }
  void retire_memory_pressure(const vk::Renderer::VideoMemoryPressure &pressure) {
    retired_memory_pressure_.recoveries += pressure.recoveries;
    retired_memory_pressure_.model_omissions += pressure.model_omissions;
    retired_memory_pressure_.texture_substitutions += pressure.texture_substitutions;
    retired_memory_pressure_.preload_stops += pressure.preload_stops;
  }
  bool health(sdlfe::HealthSnapshot &snapshot) override {
    // The render thread's copy (heaps and memory trouble counts); renderer_ is
    // replaced only on this producer thread, after the worker drains.
    snapshot = renderer_ ? renderer_->health_snapshot() : sdlfe::HealthSnapshot{};
    snapshot.mem_recoveries += retired_memory_pressure_.recoveries;
    snapshot.models_skipped += retired_memory_pressure_.model_omissions;
    snapshot.textures_swapped += retired_memory_pressure_.texture_substitutions;
    snapshot.preload_stops += retired_memory_pressure_.preload_stops;
    snapshot.skins = prepared_.skin_texture_loads();
    snapshot.page_loads = retired_page_loads_ + surface_normals_.cache.page_loads;
    snapshot.worker_waits = worker_ ? worker_->statistics().waits : 0;
    return true;
  }

  bool benchmark_ready() override {
    if (benchmark_run_ && benchmark_run_->strict()) {
      if (!wait_benchmark_idle()) {
        benchmark_run_->invalidate({}, "timed out waiting for strict benchmark startup");
        return false;
      }
      last_present_job_ = 0;
      // Startup runs outside the recorded window. Tick zero starts with
      // fresh observation IDs and no retained fixtures or effect lights.
      local_lights_clear();
      reset_lens_flare_history();
      renderer_->set_lens_flare_sky(lens_flare_sky_enabled());
    } else {
      drain();
    }
    if (!benchmark_run_ || !worker_ || !native_wsi_ || !window_bound_ ||
        bridge_config_.vsync || !renderer_->immediate_swapchain())
      return false;

    int width = 0, height = 0, drawable_width = 0, drawable_height = 0;
    SDL_GetWindowSize(window_, &width, &height);
    SDL_GetWindowSizeInPixels(window_, &drawable_width, &drawable_height);
    const auto size = [](unsigned width, unsigned height) {
      return std::to_string(width) + "x" + std::to_string(height);
    };
    const auto& config = bridge_config_;
    const auto loaded = prepared_.loaded_assets();
    const auto detail_role = [&](unsigned role) {
      const auto& bindings = surface_normals_.detail_bindings;
      return std::any_of(bindings.begin(), bindings.end(),
                         [role](const auto& entry) { return entry.second.role == role; });
    };
    const bool lights = config.effect_lights && !local_catalog_.empty();
    const bool fixtures = fixture_producer_enabled() && lights;
    const bool headlights = config.mech_headlights && !headlight_catalog_.empty() &&
                            (headlight_key_ || headlight_mouse_);
    const bool water = config.water_detail && detail_role(1) && detail_role(2);
    const bool clouds = config.cloud_detail && detail_role(3);
    try {
      sdlfe::benchmark::require_loaded_models(benchmark_run_->expected_model_lods, loaded.lods);
    } catch (const std::exception& error) {
      benchmark_run_->invalidate({}, error.what());
      return false;
    }
    for (const auto& pack : benchmark_run_->packs)
      benchmark_run_->prepared_chassis += pack.model_chassis;
    benchmark_run_->settings.merge(sdlfe::benchmark::Settings{
        {"backend", "vulkan-wsi"}, {"present_mode", "IMMEDIATE"}, {"vsync", "off"},
        {"render_worker", "on"}, {"window", size(width, height)},
        {"drawable", size(drawable_width, drawable_height)},
        {"internal", size(resident_width_, resident_height_)},
        {"antialiasing", config.antialiasing}, {"anisotropy", config.anisotropy},
        {"draw_distance", std::to_string(config.draw_distance)},
        {"geometry", config.geometry}, {"lighting", config.lighting},
        {"sun", std::to_string(lighting_.enabled)}, {"sun_shadows", std::to_string(lighting_.shadows)},
        {"dynamic_lighting", std::to_string(lights && fixtures)},
        {"water_detail", std::to_string(water)}, {"cloud_detail", std::to_string(clouds)},
        {"effect_lights", std::to_string(lights)}, {"fixture_lights", std::to_string(fixtures)},
        {"mech_headlights", std::to_string(headlights)},
        {"prepared_model_lods", std::to_string(loaded.lods)},
        {"prepared_normal_lods", std::to_string(loaded.normals)},
        {"prepared_material_lods", std::to_string(loaded.materials)},
        {"prepared_skin_bindings", std::to_string(loaded.skins)},
        {"environment_regions", std::to_string(environment_ ? environment_->regions.size() : 0)},
        {"effect_catalog_entries", std::to_string(local_catalog_.size())},
        {"headlight_catalog_entries", std::to_string(headlight_catalog_.size())},
        {"surface_detail_bindings", std::to_string(surface_normals_.detail_bindings.size())},
        {"hdr", std::to_string(display_hdr_)},
        {"samples_x", std::to_string(config.samples_x)},
        {"samples_y", std::to_string(config.samples_y)},
        {"fxaa", std::to_string(config.fxaa)},
        {"af_level", std::to_string(config.af_level)},
        {"buffer_reserve", std::to_string(config.buffer_reserve)},
        {"tl_combine", std::to_string(config.tl_combine)},
        {"fixture_shadows", std::to_string(config.fixture_shadows)},
        {"fixture_atlas_reuse", std::to_string(config.fixture_atlas_reuse)},
        {"fixture_atlas_tracked", std::to_string(config.fixture_atlas_tracked)},
        {"fixture_atlas_audit", std::to_string(config.fixture_atlas_audit)},
        {"shadow_batch", std::to_string(config.shadow_batch)},
        {"world_scale_percent", std::to_string(config.world_scale_percent)},
        {"geometry_debug_normals", std::to_string(config.geometry_debug_normals)},
        {"temporal_inputs", std::to_string(config.temporal_inputs)},
        {"fsr", std::to_string(config.fsr)},
        {"environment_packs_explicit", std::to_string(config.environment_packs_explicit)},
        {"sky_debug", config.sky_debug},
        {"parallax", std::to_string(config.parallax_materials)},
        {"prepared_cache", std::to_string(prepared_cache_enabled_)},
        {"lens_flare", std::to_string(bridge_config_.lens_flare)}});
    benchmark_lighting_settings();
    benchmark_run_->gpu = renderer_->device_name;
    benchmark_run_->driver = renderer_->driver_version;
    benchmark_swapchain_ = renderer_->swapchain_generation;
    const bool fullscreen = (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0;
    benchmark_run_->settings["window_mode_effective"] = fullscreen ? "desktop-fullscreen" : "windowed";
    if (fullscreen != (benchmark_run_->settings.at("window_mode_requested") != "windowed")) {
      benchmark_run_->invalidate({}, "effective window mode differs from request");
      return false;
    }
    const int expected_width = benchmark_run_->width;
    const int expected_height = benchmark_run_->height;
    if (width != expected_width || height != expected_height ||
        drawable_width != expected_width || drawable_height != expected_height ||
        resident_width_ != unsigned(expected_width) || resident_height_ != unsigned(expected_height)) {
      benchmark_run_->invalidate({}, "effective window, drawable or internal size differs from request");
      return false;
    }
    if (!(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS)) {
      benchmark_run_->invalidate({}, "benchmark window lacks input focus");
      return false;
    }
    benchmark_finish();
    return !benchmark_run_->failed();
  }

  void benchmark_lighting_settings() {
    const auto lighting = display_lighting();
    const auto detail = surface_detail_settings();
    auto& settings = benchmark_run_->settings;
    const auto record = [&](const char* key, auto value) {
      char buffer[48];
      const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
      settings[key] = std::string(buffer, result.ptr);
    };
    const auto record_color = [&](const char* key, const std::array<float, 3>& color) {
      for (size_t channel = 0; channel < color.size(); ++channel) {
        const auto name = std::string(key) + "." + std::to_string(channel);
        record(name.c_str(), color[channel]);
      }
    };
    record("sun_azimuth", lighting.azimuth);
    record("sun_elevation", lighting.elevation);
    record("sun_strength", lighting.strength);
    record("ambient", lighting.ambient);
    record("disc_width", lighting.disc_width);
    record("normal_strength", lighting.normal_strength);
    record("ground_normal_strength", lighting.ground_normal_strength);
    record("shadow_range", lighting.shadow_range);
    record("shadow_bias", lighting.shadow_bias);
    record("shadow_darkness", lighting.shadow_darkness);
    record("shadow_size", lighting.shadow_size);
    record("sky_source", lighting.sky_source);
    record("sky_brightness", lighting.sky_brightness);
    record("glow_strength", lighting.glow_strength);
    record("glow_focus", lighting.glow_focus);
    record("anti_brightness", lighting.anti_brightness);
    record("anti_saturation", lighting.anti_saturation);
    record("anti_haze", lighting.anti_haze);
    record("horizon_low", lighting.horizon_low);
    record("horizon", lighting.horizon);
    record("rain_wetness", lighting.rain_wetness);
    record("dust_intensity", lighting.dust_intensity);
    record("heat_shimmer", lighting.heat_shimmer);
    record("lava_glow", lighting.lava_glow);
    record("valley_fog_density", lighting.valley_fog_density);
    record("valley_fog_altitude", lighting.valley_fog_altitude);
    record("night_world_gain", lighting.night_world_gain);
    record("sdr_shadow_lift", lighting.sdr_shadow_lift);
    record("sdr_extra_shadow_lift", lighting.sdr_extra_shadow_lift);
    record("weather_enabled", int(lighting.weather_enabled));
    record("shadow_debug", int(lighting.shadow_debug));
    record("sky_active", int(lighting.sky_active));
    record("haze_active", int(lighting.haze_active));
    record("sky_manual", int(lighting.sky_manual));
    record("haze_manual", int(lighting.haze_manual));
    record("sky_shading", int(lighting.sky_shading));
    record("suppress_sky", int(lighting.suppress_sky));
    record_color("sun_color", lighting.color);
    record_color("ambient_color", lighting.ambient_color);
    record_color("sky_tint", lighting.sky_tint);
    record_color("haze_scale", lighting.haze_scale);
    record_color("haze_color", lighting.haze_color);
    record_color("glow_color", lighting.glow_color);
    record("water_strength", detail.water_strength);
    record("cloud_strength", detail.cloud_strength);
    record("detail_scale", detail.scale);
    record("detail_speed", detail.speed);
  }

  void set_benchmark_time(double time) override {
    benchmark_time_ = time;
    benchmark_effects_ = {};
  }
  bool wait_benchmark_present(double deadline) override {
    if (!last_present_job_ || !wait_strict_job(last_present_job_, deadline)) return false;
    last_present_job_ = 0;
    return true;
  }

  bool wait_benchmark_idle() override {
    if (!worker_) return true;
    const auto job = worker_->statistics().submitted;
    const double deadline = benchmark_run_->now() + sdlfe::benchmark::kStrictPresentTimeoutSeconds;
    return wait_strict_job(job, deadline);
  }

  bool wait_strict_job(std::size_t job, double deadline) {
    // A timeout fails the run, so later waits return immediately to keep shutdown bounded.
    if (strict_wait_timed_out_) return false;
    using Clock = std::chrono::steady_clock;
    // The run can use an injected clock with a different epoch.
    const auto remaining = std::chrono::duration<double>(std::max(0.0, deadline - benchmark_run_->now()));
    const auto until = Clock::now() + std::chrono::duration_cast<Clock::duration>(remaining);
    strict_wait_timed_out_ = !worker_->wait_for_job_until(job, until);
    return !strict_wait_timed_out_;
  }

  void record_strict_present(sdlfe::benchmark::FrameTag tag,
                             sdlfe::benchmark::PresentReceipt receipt,
                             const vk::Renderer::ResidentPresentResult& status) {
    sdlfe::benchmark::StrictPresent sample{tag.sequence, receipt, {}, {}};
    sdlfe::benchmark::hash_strict_pixels(sample, status.pixels.data(), status.pixels.size(),
                                       status.rgba_pixels,
                                       benchmark_run_->captures(tag.sequence));
    benchmark_run_->record_strict_present(std::move(sample));
  }
  void set_benchmark_effects(unsigned beams, unsigned explosions) override {
    benchmark_effects_.beams = beams;
    benchmark_effects_.explosions = explosions;
  }

  void benchmark_finish() override {
    const auto pressure = renderer_->memory_pressure;
    benchmark_run_->pressure = {{"recoveries", pressure.recoveries},
                                {"model_omissions", pressure.model_omissions},
                                {"texture_substitutions", pressure.texture_substitutions},
                                {"preload_stops", pressure.preload_stops}};
    if (pressure.recoveries || pressure.model_omissions ||
        pressure.texture_substitutions || pressure.preload_stops)
      benchmark_run_->invalidate({}, "video memory pressure during scene");
  }

  void drain() override {
    if (!producer_failed_) {
      flush();
      complete_local_light_packets();
    }
    if (worker_)
      worker_->drain();
  }
  bool observe_producer_views(testing::ProducerViewObserver* observer) override {
    drain();
    producer_observer_ = observer;
    renderer_->producer_view_observer = observer;
    return true;
  }
  bool can_capture_drawn_camera() const {
    return bridge_config_.temporal_inputs && !mission_targets_unusable_ &&
           !producer_failed_ && !producer_generation_exhausted_ &&
           !frontend_canvas_scope_ && !lab_preview_lighting_;
  }
  bool can_complete_drawn_frame() const {
    return bridge_config_.temporal_inputs && !mission_targets_unusable_ &&
           !producer_failed_ && !producer_generation_exhausted_ &&
           !frontend_canvas_scope_ && !lab_preview_lighting_ &&
           !reset_pending_ && !resident_frontend_ &&
           resident_width_ != 0 && resident_height_ != 0 && renderer_ != nullptr;
  }
  bool wants_drawn_camera() const override {
    return can_capture_drawn_camera() && drawn_camera_frame_.active();
  }
  void set_main_camera_pass(bool active) override {
    main_camera_pass_ = active && bridge_config_.temporal_inputs;
  }
  // True when the draws being emitted have a camera whose history is recorded.
  bool has_temporal_view() const {
    return main_camera_pass_ ||
           (producer_view_.present &&
            (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
             producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom));
  }
  // Motion for a main-camera pass is computed with the main view's projection, so a model may only
  // use it when it was projected the same way this frame.
  bool main_camera_motion_allowed(const ::platform::ModelDrawContext &context) const {
    return !main_camera_pass_ ||
           (main_projection_ && context.near_z == main_projection_->near_z &&
            context.fx_near == main_projection_->fx_near &&
            context.fy_near == main_projection_->fy_near && context.cx == main_projection_->cx &&
            context.cy == main_projection_->cy);
  }
  void begin_drawn_frame(std::uintptr_t controller, std::uint32_t mode) override {
    if (!bridge_config_.temporal_inputs) return;
    drawn_camera_frame_.begin(controller, mode);
    main_projection_.reset();
  }
  void capture_drawn_camera(const ::platform::DrawnCamera& camera) override {
    if (!wants_drawn_camera()) return;
    drawn_camera_frame_.observe(camera);
    if (camera.view.purpose == ::platform::ProducerPurpose::MainWorld)
      main_projection_ = camera.view.projection;
  }
  void end_drawn_frame(bool drawn = true) override {
    if (!bridge_config_.temporal_inputs) return;
    VisualFloatScope preserve;
    temporal_frame_since_present_ = false;
    if (drawn)
      rethrow_drawn_frame_failure();
    // Finish packets before the completion job, including locally staged light
    // packets. Re-evaluate after flushing because flush/extent checks may
    // poison mission targets or producer state.
    if (drawn && can_capture_drawn_camera()) {
      flush();
      complete_local_light_packets();
    }
    const bool effective_drawn = drawn && can_complete_drawn_frame();
    if (!effective_drawn) {
      (void)drawn_camera_frame_.abort();
      drawn_camera_frame_.invalidate(mw34::temporal::Reset::transition);
      if (renderer_) {
        const auto discard = [this]() -> std::exception_ptr {
          try {
            renderer_->discard_drawn_camera_frame();
            return {};
          } catch (...) {
            return std::current_exception();
          }
        };
        const auto failure = worker_ ? worker_->call(discard) : discard();
        if (failure)
          std::rethrow_exception(failure);
      }
      return;
    }
    // Without the render thread, prepare without advancing the producer clock so an exception
    // before History::complete leaves the active scope abortable and both clocks aligned.
    const auto packet = drawn_camera_frame_.prepare();
    if (worker_) {
      // Waiting here would make the game wait for the whole frame's drawing, every frame. Both
      // clocks count this frame as drawn even when its completion fails.
      worker_->post([this, packet] { complete_drawn_frame_on_worker(packet); });
      drawn_camera_frame_.commit();
      temporal_frame_since_present_ = true;
      return;
    }
    if (!complete_drawn_frame(packet)) {
      (void)drawn_camera_frame_.abort();
      drawn_camera_frame_.invalidate(mw34::temporal::Reset::transition);
      return;
    }
    drawn_camera_frame_.commit();
    temporal_frame_since_present_ = true;
  }
  // Returns false when the targets went away, so the frame was discarded instead.
  bool complete_drawn_frame(const mw34::temporal::DrawnFrame::Packet &packet) {
    if (producer_observer_) {
      testing::ProducerViewObservation observation{};
      observation.stage = testing::ProducerViewStage::camera_history_complete;
      observation.packet = packet.frame;
      producer_observer_->producer(observation);
    }
    if (!renderer_->has_usable_targets()) {
      renderer_->discard_drawn_camera_frame();
      return false;
    }
    renderer_->complete_drawn_camera_frame(packet);
    return true;
  }
  // An exception leaving a job would stop the render thread for good, so a failure is kept for the
  // next end_drawn_frame() instead. The producer has already counted this frame, so the history
  // must count it too; otherwise every later frame would look out of order.
  void complete_drawn_frame_on_worker(const mw34::temporal::DrawnFrame::Packet &packet) {
    VisualFloatScope preserve_worker_fp;
    bool completed = false;
    try {
      completed = complete_drawn_frame(packet);
    } catch (...) {
      std::lock_guard<std::mutex> lock(drawn_frame_failure_mutex_);
      drawn_frame_failure_ = std::current_exception();
    }
    if (!completed) {
      renderer_->camera_history = mw34::temporal::History{packet.frame};
      renderer_->discard_drawn_camera_frame();
    }
  }
  void rethrow_drawn_frame_failure() {
    std::exception_ptr failure;
    {
      std::lock_guard<std::mutex> lock(drawn_frame_failure_mutex_);
      failure = std::exchange(drawn_frame_failure_, nullptr);
    }
    if (failure)
      std::rethrow_exception(failure);
  }
  void reset_drawn_camera_history() override {
    if (!bridge_config_.temporal_inputs) return;
    VisualFloatScope preserve;
    drawn_camera_frame_.invalidate(mw34::temporal::Reset::transition);
    if (!renderer_) return;
    submit_renderer_step([this] {
      renderer_->invalidate_camera_history(mw34::temporal::Reset::transition);
    });
  }
  void set_mission_targets_unusable_for_test(bool unusable) {
    mission_targets_unusable_ = unusable;
  }
  void reset_drawn_camera_history_with_null_backend_for_test() {
    drain();
    auto saved = std::move(renderer_);
    struct Restore {
      std::unique_ptr<vk::Renderer> &slot;
      std::unique_ptr<vk::Renderer> saved;
      ~Restore() { slot = std::move(saved); }
    } restore{renderer_, std::move(saved)};
    reset_drawn_camera_history();
  }
  mw34::temporal::History camera_history_state() override {
    if (worker_) worker_->drain();
    return renderer_->camera_history;
  }
  ::platform::ProducerViewRestoreToken exchange_producer_view(
      const ::platform::ProducerView& view) override {
    require_producer_live();
    validate_producer_view(view);
    testing::ProducerViewObservation observation{};
    observation.stage = testing::ProducerViewStage::exchange;
    observation.view = view;
    if (producer_observer_) producer_observer_->producer(observation);
    ::platform::ProducerViewRestoreToken token{};
    token.previous = producer_view_;
    token.receiver_cookie = reinterpret_cast<std::uintptr_t>(this);
    token.reset_generation = producer_reset_generation_;
    token.active = true;
    producer_view_ = view;
    return token;
  }
  void restore_producer_view(const ::platform::ProducerViewRestoreToken& token) noexcept override {
    if (!token.active || token.receiver_cookie != reinterpret_cast<std::uintptr_t>(this) ||
        token.reset_generation != producer_reset_generation_ || producer_failed_)
      return;
    producer_view_ = token.previous;
    if (producer_observer_) {
      testing::ProducerViewObservation observation{};
      observation.stage = testing::ProducerViewStage::restore;
      observation.view = producer_view_;
      producer_observer_->backend(observation);
    }
  }
  void abandon_producer_work() noexcept override {
    clear_producer_work(true);
    zvid::invalidate_producer_transport(this, true);
  }
  void reset_producer_work() noexcept override {
    clear_producer_work(false);
    zvid::invalidate_producer_transport(this, false);
  }
  SceneBindingStatistics scene_binding_statistics() override {
    if (worker_)
      worker_->drain();
    std::lock_guard<std::mutex> lock(recycle_mutex_);
    return {true, scene_.textures.size(), scene_.order.size(),
            scene_.draws.size(), recycled_scenes_.size(), scene_storage_adoptions_,
            scene_.draws.capacity(), scene_.order.capacity()};
  }
  QualityStatistics quality_statistics() const override {
    if (worker_)
      worker_->drain();
    return {retired_quality_.fxaa_passes + renderer_->fxaa_passes,
            retired_quality_.anisotropic_samplers + renderer_->af_samplers,
            retired_quality_.mip_levels + renderer_->mip_levels_uploaded,
            retired_quality_.menu_ripple_passes + renderer_->menu_ripple_passes};
  }
  AssetStatistics asset_statistics() const override {
    if (worker_)
      worker_->drain();
    return {prepared_batches_,
            retired_model_draws_ + renderer_->model_draws,
            cpu_clipped_triangles_,
            named_textures_,
            retired_model_uploads_ + renderer_->model_uploads,
            retired_lit_draws_ + renderer_->sun_world_draws +
                renderer_->sun_model_draws + renderer_->sun_tl_draws,
            retired_normal_draws_ + renderer_->normal_draws,
            retired_geometry_buffers_ + renderer_->retired_model_buffers,
            gpu_prepared_vertices_,
            early_prepared_models_,
            prepared_cpu_fallback_batches_,
            surface_normals_.cache.world_bytes,
            surface_normals_.peak_decoded_bytes,
            std::uint64_t(
                std::count_if(surface_normals_.cache.pages.begin(),
                              surface_normals_.cache.pages.end(),
                              [](const auto &page) { return page.loaded; })),
            surface_normals_.cache.page_loads,
            binding_rejected_mismatch_,
            native_fingerprint_evaluations_,
            deferred_material_admissions_,
            std::uint64_t(native_geometry_.size()),
            native_geometry_prune_passes_};
  }
  // Capacity the current producer Scene retains from earlier packets (adopted from the pool).
  std::size_t retained_scene_capacity_bytes() const {
    const auto terms = packet_byte_terms(scene_);
    return terms.vertices + terms.color_depth + terms.draws + terms.order + terms.textures +
           terms.clears;
  }
  static testing::PacketByteBreakdown packet_byte_breakdown_for_test(const vk::Scene &scene) {
    const auto terms = packet_byte_terms(scene);
    return {terms.geometry, terms.lit_normals, terms.raw_fog, checked_packet_total(terms),
            terms.native_alpha};
  }
  testing::StagingTestState staging_state_for_test() {
    return {staging_peak_bytes_,        staging_early_completions_, staging_early_log_lines_,
            staging_first_flush_bytes_, staging_first_flush_packets_,
            recycled_scene_count_for_test(), retained_scene_capacity_bytes(),
            staging_oversized_packets_, staging_oversized_log_lines_};
  }
  testing::NamedTextureTestState named_texture_state_for_test(int32_t handle) {
    const auto &entry = textures_.at(std::size_t(handle));
    return {entry.width,         entry.height,         entry.source_width,
            entry.source_height, upload_pixels(handle),
            entry.pack16};
  }
  // #521 test switches that act inside a mission. They live on the Renderer,
  // which a scene reset replaces, so the first mission start only marks them
  // wanted; they are applied to the live Renderer, never one a pending reset is
  // about to replace (then ensure_extent applies them to the new one).
  void arm_test_switches_once(const ::platform::MissionIdentity &identity) {
    if (test_switches_requested_ || identity.world_index < 0 || identity.number <= 0)
      return;
    test_switches_requested_ = true;
    apply_pending_test_switches();
  }
  void apply_pending_test_switches() {
    if (!test_switches_requested_ || test_switches_applied_ || reset_pending_ || !renderer_)
      return;
    // Both callers have the worker idle: mission_changed has just drained, and
    // ensure_extent drained before replacing the Renderer.
    test_switches_applied_ = true;
    if (bridge_config_.test_fail_alloc) {
      vk::PreloadFaultInjection fault{};
      fault.fail_next_play_texture_allocations = bridge_config_.test_fail_alloc;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer_->set_preload_fault(fault);
    }
    if (bridge_config_.test_device_lost)
      renderer_->hang_gpu_after(std::chrono::seconds(30));
  }
  void set_preload_fault_for_test(const vk::PreloadFaultInjection &fault) {
    drain();
    renderer_->set_preload_fault(fault);
  }
  void set_preload_batch_cap_for_test(std::uint64_t bytes) {
    drain();
    renderer_->set_preload_batch_cap_for_test(bytes);
  }
  void set_preload_memory_block_cap_for_test(std::uint64_t bytes) {
    if (worker_)
      worker_->drain();
    renderer_->set_preload_memory_block_cap_for_test(bytes);
  }
  testing::PreloadTestState preload_state_for_test() {
    drain();
    auto result = preload_test_state_;
    result.last_preload_stopped = renderer_->preload_stopped();
    result.stop_info = renderer_->preload_stop_info();
    result.preload_allocation_attempts = renderer_->preload_allocation_attempts();
    result.preload_allocation_successes = renderer_->preload_allocation_successes();
    result.batch_submissions = renderer_->preload_batch_submissions();
    result.peak_batch_bytes = renderer_->preload_peak_bytes();
    result.pending_count = renderer_->preload_pending_count();
    result.peak_pending_count = renderer_->preload_peak_pending();
    result.tracked_device_local_bytes = renderer_->tracked_device_local_bytes();
    result.live_allocation_count = renderer_->live_allocation_count();
    for (const auto &receipt : submitted_textures_)
      result.completed_texture_handles.push_back(int32_t((receipt.first - 1) / 2));
    return result;
  }
  std::size_t texture_memory_log_count_for_test() const { return texture_memory_log_count_; }
  bool texture_receipt_for_test(int32_t handle, bool sharp) {
    drain();
    return submitted_textures_.count(std::uint64_t(handle) * 2 + unsigned(sharp) + 1) != 0;
  }
  vk::Renderer &backend_for_test() { drain(); return *renderer_; }
#include "geometry_frame_adapter.inc"
#include "geometry_reference_adapter.inc"
#include "prepared_gpu_adapter.inc"
#include "renderer/surface_normals_stage.inc"
private:
#include "renderer/local_light_runtime.inc"
public:
  int32_t surface_normal_texture(int normal_index) {
    const auto found = surface_normal_textures_.find(normal_index);
    if (found != surface_normal_textures_.end()) {
      return found->second;
    }
    const auto &norm_img = surface_normal_image(normal_index);
    mw34::timing::ScopedDuration upload_timer(
        producer_resource_timing_.page_upload_target());
    const auto handle = create_sourced_texture(
        int(norm_img.width), int(norm_img.height),
        reinterpret_cast<const uint8_t *>(norm_img.pixels32.data()), vk::TextureSource::normal);
    // The copy just made is given up once it has been sent (upload_pixels).
    textures_.at(std::size_t(handle)).forget_derived_bindings();
    textures_.at(std::size_t(handle)).world_normal = normal_index;
    surface_normal_textures_.emplace(normal_index, handle);
    return handle;
  }

  bool has_environment_pom_sources() const {
    if (!bridge_config_.parallax_materials || !environment_)
      return false;
    if (!environment_->material_targets.empty())
      return true;
    for (const auto &[region, resources] : environment_->resources) {
      if (resources.count(::platform::prepared::EnvironmentRole::surface_materials) ||
          resources.count(::platform::prepared::EnvironmentRole::ground_materials))
        return true;
    }
    return false;
  }

  std::shared_ptr<const ::platform::DeferredMaterialBinding>
  capture_deferred_material_binding(int32_t texture) override {
    VisualFloatScope preserve;
    if (texture < 0 || std::size_t(texture) >= textures_.size())
      return {};
    const bool normal_admission = lighting_.normals &&
        (!bridge_config_.native_material_sidecar.empty() ||
         has_environment_pom_sources());
    const auto fixture = capture_fixture_polygon(texture);
    const bool has_headlight_lenses = !native_context_.headlight_lenses.empty();
    if (!normal_admission && !fixture && !has_headlight_lenses)
      return {};
    if (normal_admission)
      surface_normals_load(); // Reset can make a deferred draw first.
    const auto &key = textures_[texture].surface_key;
    auto receipt = std::make_shared<NativeDeferredBinding>();
    receipt->owner = material_binding_owner_;
    receipt->key = textures_[texture].surface_key;
    receipt->epoch = group_load_epoch_;
    receipt->version = textures_[texture].version;
    receipt->texture = texture;
    receipt->fixture = fixture;
    if (has_headlight_lenses) {
      receipt->headlight_lenses = native_context_.headlight_lenses;
      receipt->headlight_lens_generation = native_context_.headlight_lens_generation;
      receipt->headlight_lens_root = native_context_.headlight_lens_root;
      receipt->headlight_lens_view = native_context_.headlight_lens_view;
    }
    if (normal_admission) {
      receipt->surface_parameters = native_surface_parameters(key, texture);
      receipt->height_binding = native_height_binding(key, texture);
      receipt->normal_index = surface_normal_index(receipt->key, true, texture);
    }
    return receipt;
  }
  void begin_deferred_material_draw(
      std::shared_ptr<const ::platform::DeferredMaterialBinding> receipt)
      override {
    deferred_material_binding_ = std::move(receipt);
  }
  void end_deferred_material_draw() noexcept override {
    deferred_material_binding_.reset();
  }
  void invalidate_material_geometry() noexcept override {
    native_context_.fingerprint_computed = false;
    native_context_.fingerprint.reset();
  }
  bool wants_material_context() const override {
    return fixture_producer_enabled() || headlight_lens_producer_enabled() ||
           fixture_trace_run().open() ||
           (lighting_.normals &&
            (!bridge_config_.native_material_sidecar.empty() ||
             has_environment_pom_sources() ||
             bridge_config_.trace_native_bindings));
  }
  bool wants_model_context() const override {
    return scenery_placeholder_enabled_ || !prepared_.empty() || wants_material_context();
  }
  void
  begin_material_draw(const ::platform::MaterialDrawContext &context) override {
    native_context_.material = context;
    native_context_.material_active = true;
    if(fixture_trace_run().open()) fixture_trace_native("native-material",context,-1,nullptr);
  }
  void end_material_draw() noexcept override {
    native_context_.material = {};
    native_context_.material_active = false;
  }
  bool wants_missile_exhaust() const override { return bridge_config_.missile_exhaust; }
  // Ours (#997): the world rain, and the campaign table's rain for this mission.
  bool wants_world_rain() const override { return bridge_config_.world_rain; }
  bool wants_canopy_drops() const override { return bridge_config_.canopy_drops; }
  bool wants_gpu_canopy_drops() const override { return bridge_config_.canopy_drops; }
  float campaign_rain_intensity() const override { return campaign_rain_intensity_; }
  // The world wets while it rains and dries after, on the game's clock: a
  // paused or frozen clock holds it, and the zoom view's second call in the
  // same frame adds nothing.
  // Ours (#1148): Vulkan simulates and rasterizes cockpit droplets on the GPU;
  // CPU canopy_field pixel uploads are intentionally unused on this backend.
  void canopy_field(const uint8_t * /*rgba*/, int /*width*/, int /*height*/) override {}
  void canopy_update(const ::platform::Render3D::CanopyUpdate &update) override {
    if (!bridge_config_.canopy_drops)
      return;
    VisualFloatScope float_scope;
    auto next = mw34::world_rain::sanitize_canopy_update(update);
    if (canopy_reset_pending_) {
      next.reset = 1u;
      canopy_reset_pending_ = false;
    }
    if (pending_canopy_update_.active) {
      next.reset = (next.reset || pending_canopy_update_.reset) ? 1u : 0u;
      if (!update.reset)
        next.dt = std::min(mw34::world_rain::kCanopyMaxStepSeconds,
                           pending_canopy_update_.dt + next.dt);
    }
    next.active = true;
    pending_canopy_update_ = next;
  }
  void world_rain_frame(float intensity, float seconds) override {
    if (!bridge_config_.world_rain)
      return;
    VisualFloatScope float_scope;
    if (rain_clock_valid_ && seconds > rain_clock_)
      world_wetness_ = mw34::world_rain::next_wetness(world_wetness_, intensity, seconds - rain_clock_);
    if (rain_clock_valid_ && seconds > rain_clock_)
      world_puddles_ = mw34::world_rain::next_puddles(world_puddles_, intensity, seconds - rain_clock_);
    // A preview for screenshots and look reviews: MW3_RAIN_PREVIEW_PUDDLES=0..1
    // soaks the world at once and holds the puddles at that level, instead of
    // waiting minutes of game time for them to fill.
    if (const char *preview = std::getenv("MW3_RAIN_PREVIEW_PUDDLES")) {
      world_puddles_ = std::clamp(float(std::atof(preview)), 0.0f, 1.0f);
      world_wetness_ = 1.0f;
    }
    rain_clock_ = seconds;
    rain_clock_valid_ = true;
  }
  // The lightning's light for the next scene (the main view's call; the zoom
  // view repeats the same values).
  void world_lightning(float flash, float azimuth, float elevation) override {
    if (!bridge_config_.world_rain)
      return;
    lightning_ = {std::isfinite(flash) ? std::max(flash, 0.0f) : 0.0f, azimuth, elevation};
  }
  // The main view's camera for the wet screen pass; the zoom window has no pass.
  void world_rain_camera(const float rows_and_eye[12]) override {
    if (!bridge_config_.world_rain || !rows_and_eye)
      return;
    if (producer_view_.present && producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom)
      return;
    std::copy(rows_and_eye, rows_and_eye + 12, wet_camera_.begin());
    wet_camera_valid_ = true;
  }
  // Ours (#895): the rocket bodies of the view being drawn. Only the main
  // world view feeds the nozzle lights; the zoom view draws the same rockets
  // again and must not light them twice.
  void missile_exhausts(const ::platform::MissileExhaust *bodies, std::size_t count) override {
    // Called from the guest's world render: its arithmetic must not leave
    // floating-point flags behind.
    VisualFloatScope float_scope;
    if (producer_view_.present && producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom)
      return;
    std::vector<std::uint64_t> keys;
    keys.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
      keys.push_back(bodies[i].id);
    const auto ids = missile_light_ids_.assign(keys);
    missile_nozzles_.clear();
    for (std::size_t i = 0; i < count; ++i) {
      const auto &body = bodies[i];
      mw34::missile_exhaust::Nozzle nozzle;
      nozzle.id = ids[i];
      const float behind = body.length * mw34::missile_exhaust::kLightBehindNozzle;
      for (int c = 0; c < 3; ++c)
        nozzle.position[c] = body.nozzle[c] + body.axis[c] * behind;
      missile_nozzles_.push_back(nozzle);
    }
    missile_nozzles_frame_ = presented_frames_.load();
  }
  // Ours (#939, #1049): enhanced explosions. Loading eligibility is separate
  // from active replacement: active replacement requires a valid request,
  // loaded visual catalog, all seven valid sheet handles, and completed GPU
  // upload receipts.
  bool enhanced_explosions_requested() const {
    return !bridge_config_.enhanced_explosions_catalog.empty();
  }
  bool blast_sheets_loading_eligible() const {
    return enhanced_explosions_requested() &&
           active_blast_catalog() != nullptr &&
           !bridge_config_.blast_sheets.empty();
  }
  bool is_blast_sheet_texture_key(std::uint64_t key) const {
    for (const auto handle : blast_sheet_textures_) {
      if (handle >= 0 && std::uint64_t(handle) * 2 + 1 == key)
        return true;
    }
    return false;
  }
  bool blast_sheets_have_all_receipts() const {
    if (!blast_sheets_loading_eligible())
      return false;
    if (blast_sheets_state_ != BlastSheetsState::prepared &&
        blast_sheets_state_ != BlastSheetsState::ready)
      return false;
    for (const auto handle : blast_sheet_textures_) {
      if (handle < 0 || std::size_t(handle) >= textures_.size())
        return false;
      const auto &entry = textures_[std::size_t(handle)];
      if (!entry.has_content() || entry.width == 0 || entry.height == 0)
        return false;
      const std::uint64_t key = std::uint64_t(handle) * 2 + 1;
      const auto found = submitted_textures_.find(key);
      if (found == submitted_textures_.end() ||
          found->second != std::array<std::uint64_t, 3>{entry.version, entry.width, entry.height})
        return false;
    }
    return true;
  }
  bool blast_sheets_preload_eligible() const {
    return mission_world_loaded_ && blast_sheets_loading_eligible() &&
           (blast_sheets_state_ == BlastSheetsState::prepared ||
            blast_sheets_state_ == BlastSheetsState::ready) &&
           !blast_sheets_have_all_receipts();
  }
  void log_blast_state_if_changed() {
    const bool requested = enhanced_explosions_requested();
    const bool effective = wants_modern_blasts();
    const char *reason = (!requested || effective) ? "none" : blast_fallback_reason_;
    if (blast_logged_state_valid_ &&
        blast_logged_requested_ == requested &&
        blast_logged_effective_ == effective &&
        std::strcmp(blast_logged_reason_, reason) == 0)
      return;
    blast_logged_state_valid_ = true;
    blast_logged_requested_ = requested;
    blast_logged_effective_ = effective;
    blast_logged_reason_ = reason;
    MW3_LOG(I, "[ENHANCED_EXPLOSIONS] requested=%d effective=%d reason=%s\n",
            requested ? 1 : 0, effective ? 1 : 0, reason);
  }
  void invalidate_blast_sheets_readiness(const char *reason) {
    const bool was_ready = blast_sheets_state_ == BlastSheetsState::ready;
    if (was_ready)
      blast_sheets_state_ = BlastSheetsState::prepared;
    blast_tracker_.clear();
    fire_tracker_.clear();
    if (was_ready) {
      blast_fallback_reason_ = reason;
      log_blast_state_if_changed();
    }
  }
  void refresh_blast_sheets_readiness() {
    if (blast_sheets_state_ != BlastSheetsState::prepared &&
        blast_sheets_state_ != BlastSheetsState::ready)
      return;
    if (blast_sheets_have_all_receipts()) {
      blast_sheets_state_ = BlastSheetsState::ready;
      blast_fallback_reason_ = "none";
    } else {
      blast_sheets_state_ = BlastSheetsState::prepared;
      blast_tracker_.clear();
      fire_tracker_.clear();
      blast_fallback_reason_ = "preload-incomplete";
    }
    log_blast_state_if_changed();
  }
  // Texture key to the version, width and height last sent to the card.
  using TextureReceipts = std::map<std::uint64_t, std::array<std::uint64_t, 3>>;
  // Ours (#1421): missions in the same world keep the renderer, so the card still
  // holds most textures when the next one starts. Without their receipts the pixels
  // of each one were prepared again at its next draw, and a world normal map, which
  // keeps no copy in RAM (#1277), was read from disk again for that. The card is
  // asked about each texture, because work dropped at the change may not have sent
  // its own. Call only after drain(): the render worker changes what the card holds.
  void keep_receipts_of_textures_on_card() {
    const TextureReceipts cleared_receipts = std::exchange(cleared_receipts_, {});
    if (!renderer_ || reset_pending_)
      return;
    for (const auto &[key, stamp] : cleared_receipts) {
      const auto &[version, width, height] = stamp;
      if (renderer_->texture_completed(key, version, unsigned(width), unsigned(height)))
        submitted_textures_.emplace(key, stamp);
    }
  }
  void sync_freed_texture_receipts() {
    // Every texture bind asks, so the usual "nothing was freed" must cost one read.
    if (!renderer_ || !renderer_->freed_textures_waiting())
      return;
    bool blast_receipt_lost = false;
    for (const auto freed_key : renderer_->take_freed_texture_keys()) {
      if (submitted_textures_.erase(freed_key)) {
        if (is_blast_sheet_texture_key(freed_key))
          blast_receipt_lost = true;
        else
          receipts_to_restore_.insert(freed_key);
      }
    }
    if (blast_receipt_lost)
      invalidate_blast_sheets_readiness("receipt-lost");
  }
  bool wants_modern_blasts() const override {
    return !reset_pending_ &&
           blast_sheets_state_ == BlastSheetsState::ready &&
           blast_sheets_have_all_receipts();
  }
  std::size_t take_blasts(::platform::Blast *out, std::size_t capacity) override {
    sync_freed_texture_receipts();
    if (!wants_modern_blasts()) {
      blast_tracker_.clear();
      return 0;
    }
    return blast_tracker_.take(out, capacity);
  }
  std::size_t burning_fires(::platform::Blast *out, std::size_t capacity) override {
    sync_freed_texture_receipts();
    if (!wants_modern_blasts()) {
      fire_tracker_.clear();
      return 0;
    }
    return fire_tracker_.live(out, capacity, local_time_);
  }
  void wreck_fire_areas(const ::platform::Blast *areas, std::size_t count) override {
    if (!wants_modern_blasts()) {
      fire_tracker_.clear();
      return;
    }
    fire_tracker_.set_wreck_areas(areas, count);
  }
  void note_blast(const char *line) override {
    if (line && blast_lines_logged_ < 400) {
      ++blast_lines_logged_;
      MW3_LOG(I, "[BLAST] %s\n", line);
    }
  }
  // Blasts draw from the sheets only once all seven handles are valid and have
  // completed GPU upload receipts from mission preload, never mid-fight.
  bool blast_sheets_ready() override {
    sync_freed_texture_receipts();
    return wants_modern_blasts();
  }
  // Reading the sheet files starts with the renderer only on a valid request
  // with both a loaded visual catalog and a sheet directory.
  void start_blast_sheet_decode() {
    if (blast_sheets_state_ != BlastSheetsState::not_started)
      return;
    if (!enhanced_explosions_requested() || !active_blast_catalog())
      return;
    if (bridge_config_.blast_sheets.empty()) {
      blast_fallback_reason_ = "sheets-dir-missing";
      blast_sheets_state_ = BlastSheetsState::failed;
      return;
    }
    const auto folder = std::filesystem::u8path(bridge_config_.blast_sheets);
    blast_sheet_loading_ = std::async(std::launch::async, [folder] {
      return mw34::blasts::load_blast_sheet_images(folder);
    });
    blast_sheets_state_ = BlastSheetsState::loading;
    blast_fallback_reason_ = "sheets-loading";
  }
  // Runs during a mission load, where waiting is fine: finishes the read and
  // makes the sheet textures, which the mission preload then uploads.
  void prepare_blast_sheets() {
    if (blast_sheets_state_ != BlastSheetsState::loading || !blast_sheets_loading_eligible())
      return;
    // The sheets are optional art: a bad folder falls back cleanly to stock.
    // No handle yet: a failed load must not release texture 0.
    blast_sheet_textures_.fill(-1);
    try {
      const auto images = blast_sheet_loading_.get();
      if (images.size() != blast_sheet_textures_.size())
        throw std::runtime_error("incomplete blast sheet set");
      for (std::size_t index = 0; index < images.size(); ++index) {
        if (!images[index])
          throw std::runtime_error("missing decoded blast sheet");
        const auto &image = *images[index];
        const int32_t handle =
            create_texture(int(image.width), int(image.height),
                           reinterpret_cast<const uint8_t *>(image.pixels.data()), 1);
        if (handle < 0 || std::size_t(handle) >= textures_.size() ||
            !textures_[std::size_t(handle)].has_content())
          throw std::runtime_error("invalid blast sheet texture handle");
        blast_sheet_textures_[index] = handle;
      }
      blast_sheets_state_ = BlastSheetsState::prepared;
      blast_fallback_reason_ = "sheets-pending-upload";
      MW3_LOG(I, "[BLAST_SHEETS] prepared %zu sheets\n", images.size());
      log_blast_state_if_changed();
    } catch (const std::exception &) {
      for (const auto handle : blast_sheet_textures_)
        if (handle >= 0) release_texture(handle);
      blast_sheet_textures_.fill(-1);
      blast_sheets_state_ = BlastSheetsState::failed;
      blast_fallback_reason_ = "sheets-load-failed";
      MW3_LOG(W, "[BLAST_SHEETS] unavailable reason=%s\n", blast_fallback_reason_);
      log_blast_state_if_changed();
    }
  }
  void note_effect_script(const char *name) override {
    if (name && effect_scripts_.size() < 512)
      ++effect_scripts_[name];
  }
  bool replaces_model_geometry() const override {
    return suppress_model_draws_;
  }
  void end_model_draw() noexcept override {
    suppress_model_draws_ = false;
    native_context_ = {};
    if(fixture_trace_run().open()) fixture_trace_pose_ = {};
  }
  void select_terrain_cell(int32_t world, int32_t x, int32_t z) override {
    VisualFloatScope float_scope;
    if (!bridge_config_.parallax_materials || !lighting_.normals || !environment_ ||
        !environment_->streamed_heights || world < 0 || x < 0 || z < 0 ||
        current_mission_id_.empty() ||
        ::platform::prepared::environment_region(current_mission_id_) != "operation1") {
      streamed_height_cache_.reset();
      streamed_height_cell_.reset();
      return;
    }
    const auto &index = *environment_->streamed_heights;
    const auto &budget = prepared_.surface_budget();
    if (!streamed_height_cache_) {
      streamed_height_cache_ =
          std::make_unique<mw34::materials::StreamedHeightCache>(budget, index.images);
      streamed_height_cell_.reset();
    }
    const auto cell = std::make_tuple(zcls::world_source_epoch(), std::uint32_t(world), x, z);
    const bool changed = streamed_height_cell_ != cell;
    // The mission's first cell is read here, before play, so the opening view has its
    // relief. Later cells are read by the cache's loader thread: until one arrives, its
    // ground is drawn without relief, as when memory is short.
    const bool first_cell = !streamed_height_cell_;
    const std::size_t arrived = streamed_height_cache_->collect();
    const bool room_for_deferred =
        !streamed_height_deferred_.empty() && budget->used() < streamed_height_sample_;
    if (!changed && !arrived && !room_for_deferred)
      return;
    if (changed) {
      std::vector<std::size_t> desired;
      std::set<std::size_t> seen;
      for (int distance = 0; distance <= 2; ++distance)
        for (int dx = -1; dx <= 1; ++dx)
          for (int dz = -1; dz <= 1; ++dz) {
            if (std::abs(dx) + std::abs(dz) != distance)
              continue;
            const auto subset = index.subsets.find({std::uint32_t(world), x + dx, z + dz});
            if (subset != index.subsets.end())
              for (auto id : subset->second)
                if (seen.insert(id).second)
                  desired.push_back(id);
          }
      streamed_height_cache_->select(desired);
      streamed_height_deferred_ = std::move(desired);
      streamed_height_cell_ = cell;
    }
    std::size_t admitted = 0;
    std::vector<std::size_t> deferred;
    using Request = mw34::materials::StreamedHeightCache::Request;
    for (auto id : streamed_height_deferred_) {
      if (first_cell) {
        if (streamed_height_cache_->acquire(id))
          ++admitted;
        else
          deferred.push_back(id);
        continue;
      }
      const Request request = streamed_height_cache_->request(id);
      if (request == Request::ready)
        ++admitted;
      else if (request == Request::no_room)
        deferred.push_back(id);
    }
    streamed_height_deferred_.swap(deferred);
    streamed_height_sample_ = budget->used();
    MW3_LOG(I,
                 "[C1_HEIGHT_STREAM] world=%d cell=%d,%d available=%zu loading=%zu deferred=%zu "
                 "decoded_bytes=%llu peak_decoded_bytes=%llu\n",
                 world, x, z, admitted + arrived, streamed_height_cache_->loading(),
                 streamed_height_deferred_.size(),
                 static_cast<unsigned long long>(streamed_height_sample_),
                 static_cast<unsigned long long>(budget->peak()));
  }

  struct SceneryBinding {
    std::uint32_t slot;
    int part;
    std::array<float, 3> position;
  };

  std::optional<SceneryBinding>
  scenery_binding(const ::platform::ModelDrawContext &context) const {
    if (!scenery_placeholder_enabled_ || context.morphing || context.overlay ||
        context.second_pass || !context.model_to_camera || !context.model_to_world)
      return std::nullopt;
    const auto *node = static_cast<const zcls::Node *>(context.node);
    const int part = scenery_placeholder::bound_part(node);
    if (part < 0)
      return std::nullopt;
    const auto *world = context.model_to_world;
    return SceneryBinding{node->source_asset->world->model_slot, part,
                          {world[9], world[10], world[11]}};
  }

  bool wants_scenery_facade(const ::platform::ModelDrawContext &context) const override {
    const auto binding = scenery_binding(context);
    return binding && binding->part == int(scenery_placeholder::far_mesh);
  }

  void note_scenery_draw(std::uint32_t slot, int part, const std::array<float, 3> &position) {
    if (scenery_drawn_.insert(slot).second)
      MW3_LOG(I, "[SCENERY_PLACEHOLDER] draw slot=%u part=%d at %.2f,%.2f,%.2f\n",
              slot, part, position[0], position[1], position[2]);
  }

  void begin_model_draw(const ::platform::ModelDrawContext &context) override {
    // Visual retargeting/fog must not leak exception flags or rounding state
    // into the native polygon producer that resumes after this callback.
    VisualFloatScope float_scope;
    suppress_model_draws_ = false;
    native_context_ = {};
    if (mission_targets_unusable_) {
      suppress_model_draws_ = true;
      return;
    }
    if (wants_material_context()) {
      native_context_.node = static_cast<const zcls::Node *>(context.node);
      native_context_.model =
          native_context_.node ? native_context_.node->model : nullptr;
      native_context_.epoch = group_load_epoch_;
      native_context_.height_eligible = native_ground_eligible(context);
    }
    fixture_model_scope(context);
    if(fixture_trace_run().open()) fixture_trace_model(context);
    ensure_extent();
    if (mission_targets_unusable_) {
      suppress_model_draws_ = true;
      return;
    }
    // One local diagnostic covers every batch emitted in this begin_model_draw
    // scope, seeded from any stock refusal already counted before the callback.
    ::platform::CpuDrawDiagnostic prepared_cpu_diagnostic = context.cpu_diagnostic;
    if (const auto binding = scenery_binding(context)) {
      ensure_geometry_scene();
      emit_prepared(scenery_placeholder::draw(unsigned(binding->part), context), context,
                    prepared_cpu_diagnostic);
      note_scenery_draw(binding->slot, binding->part, binding->position);
      suppress_model_draws_ = true;
      return;
    }
    const bool gpu_skinning = geometry_mode_ != cc::geometry::Mode::legacy &&
                              geometry_mode_ != cc::geometry::Mode::cpu_reference;
    const auto draws = prepared_.draw(context, gpu_skinning, lab_preview_lighting_);
    if (!draws.replace) {
      capture_native_headlight_lenses(context);
      return;
    }
    if (benchmark_run_ && benchmark_run_->armed())
      ++benchmark_run_->prepared_model_draws;
    if (scene_.hud && !scene_.draws.empty()) {
      flush();
      ensure_extent();
    }
    scene_.hud = false;
    for (const auto &draw : draws.batches)
      emit_prepared(draw, context, prepared_cpu_diagnostic);
    suppress_model_draws_ = true;
  }
  const char *driver_name() const override {
    return native_wsi_ ? "Core Critical Vulkan/SDL WSI"
                       : "Core Critical Vulkan/DXGI";
  }
  void set_shape(const sdlfe::FrameShape *shape) override { shape_ = shape; }
  bool set_frontend_canvas(bool active) override {
    const bool previous = frontend_canvas_scope_;
    if (previous == active)
      return previous;
    std::exception_ptr flush_error;
    if (!producer_failed_ && !scene_.order.empty()) {
      try {
        flush();
      } catch (...) {
        if (active)
          throw;
        flush_error = std::current_exception();
      }
    }
    frontend_canvas_scope_ = active;
    if (active) reset_drawn_camera_history();
    scene_.frontend_canvas = active;
    if (scene_.order.empty()) {
      scene_.width = 0;
      scene_.height = 0;
    }
    if (flush_error)
      std::rethrow_exception(flush_error);
    return previous;
  }
  // Typed mission-change callback from the native missions object: owns the
  // canonical mission ID and the resolved campaign lighting/policy. Unknown or
  // failed identities clear any prior state (no stale profile).
  bool mission_targets_unusable() const noexcept override {
    return mission_targets_unusable_;
  }
  void mission_scene_changed(const ::platform::MissionIdentity& identity, bool world_loaded) override {
    mission_targets_refused_ = false;
    mission_targets_unusable_ = false;
    mission_world_loaded_ = world_loaded;
    mission_targets_admitted_ = false;
    mission_targets_device_generation_ = 0;
    failed_resize_extent_ = {};
    if (!world_loaded) {
      mission_target_width_ = mission_target_height_ = 0;
      committed_mission_target_width_ = committed_mission_target_height_ = 0;
    }
    if (world_loaded)
      prepare_blast_sheets();  // before mission_changed, whose preload uploads them
    // Before mission_changed too, whose texture preparation takes most of the
    // mission load: the sidecar loads on its own thread meanwhile.
    if (world_loaded)
      prefetch_terrain_detail();
    mission_changed(identity);
    verify_scenery_placeholder(identity, world_loaded);
  }
  std::pair<uint32_t, uint32_t> resolve_mission_target_extent(
      uint32_t logical_width, uint32_t logical_height,
      uint32_t drawable_width = 0, uint32_t drawable_height = 0) const {
    int w = int(drawable_width), h = int(drawable_height);
    if (w <= 0 || h <= 0) {
      if (native_wsi_ && window_state_tracker_) {
        const auto state = window_state_tracker_->sample_and_get();
        w = state.drawable_width;
        h = state.drawable_height;
      } else if (window_) {
        SDL_GetWindowSizeInPixels(window_, &w, &h);
      }
    }
    if (w <= 0 || h <= 0) {
      w = logical_width > 0 ? int(logical_width)
                            : (resident_width_ ? int(resident_width_) : 640);
      h = logical_height > 0 ? int(logical_height)
                             : (resident_height_ ? int(resident_height_) : 480);
    }
    sdlfe::FrameShape shape = shape_ ? *shape_ : sdlfe::FrameShape{};
    shape.menu = false;
    shape.canvas_w = 0;
    shape.canvas_h = 0;
    if (logical_width > 0 && logical_height > 0) {
      shape.frame_w = int(logical_width);
      shape.frame_h = int(logical_height);
    }
    const auto fit = sdlfe::fit_rect(float(w), float(h), shape);
    return {std::max(1U, unsigned(std::max(1.0f, fit.w))),
            std::max(1U, unsigned(std::max(1.0f, fit.h)))};
  }
  vk::Renderer::MissionTargetPrepResult prepare_mission_targets_sync(
      uint32_t target_width, uint32_t target_height) {
    forget_hud();
    struct MissionTargetPrepOutcome {
      vk::Renderer::MissionTargetPrepResult result{
          vk::Renderer::MissionTargetPrepResult::ready};
      std::exception_ptr failure{};
    };
    const auto prepare = [this, target_width, target_height]() -> MissionTargetPrepOutcome {
      try {
        const auto config = renderer_->mission_target_config(true);
        return {renderer_->prepare_mission_targets(target_width, target_height, config), {}};
      } catch (...) {
        return {vk::Renderer::MissionTargetPrepResult::ready, std::current_exception()};
      }
    };
    const auto outcome = worker_ ? worker_->call(prepare) : prepare();
    if (outcome.failure)
      std::rethrow_exception(outcome.failure);
    return outcome.result;
  }
  struct SyncResizeOutcome {
    vk::Renderer::MissionTargetPrepResult result{
        vk::Renderer::MissionTargetPrepResult::ready};
    bool usable{false};
    bool mission_targets_active{false};
    bool frontend_active{false};
    unsigned scene_width{0};
    unsigned scene_height{0};
    std::exception_ptr failure{};
  };
  SyncResizeOutcome try_resize_target_sync(unsigned next_width, unsigned next_height,
                                           bool frontend, bool require_mission) {
    if (worker_)
      worker_->drain();
    forget_hud();
    const auto resize = [this, next_width, next_height, frontend,
                         require_mission]() -> SyncResizeOutcome {
      try {
        const auto result = renderer_->try_resize_target(
            next_width, next_height, frontend, require_mission);
        const bool usable = require_mission
                                ? renderer_->has_usable_mission_targets()
                                : renderer_->has_usable_targets();
        return {result, usable, renderer_->has_usable_mission_targets(),
                renderer_->frontend_canvas(), renderer_->scene_width(),
                renderer_->scene_height(), {}};
      } catch (...) {
        return {vk::Renderer::MissionTargetPrepResult::ready, false, false, false,
                0, 0, std::current_exception()};
      }
    };
    const auto outcome = worker_ ? worker_->call(resize) : resize();
    if (outcome.failure)
      std::rethrow_exception(outcome.failure);
    return outcome;
  }
  void mark_mission_targets_unusable() {
    mission_targets_unusable_ = true;
    mission_targets_refused_ = true;
    mission_targets_admitted_ = false;
    mission_targets_device_generation_ = 0;
    resident_mission_targets_ = false;
    resident_frontend_ = false;
    failed_resize_extent_ = {};
    surface_normals_.preload_pending = false;
    prepared_preload_pending_ = false;
    first_world_preload_pending_ = false;
    clear_producer_work(false);
    drain();
    scene_ = {};
    invalidate_scene_bindings();
    release_recycled_scenes();
    scenery_drawn_.clear();
    MW3_LOG(W,
            "Core renderer: mandatory mission targets unusable after "
            "device/target invalidation (out of video memory)\n");
  }
  ::platform::MissionAdmission prepare_mission_scene(
      const ::platform::MissionIdentity& identity, bool world_loaded,
      uint32_t gameplay_width, uint32_t gameplay_height) override {
    return prepare_mission_scene_for_drawable(
        identity, world_loaded, gameplay_width, gameplay_height, 0, 0);
  }
  ::platform::MissionAdmission prepare_mission_scene_for_drawable(
      const ::platform::MissionIdentity& identity, bool world_loaded,
      uint32_t gameplay_width, uint32_t gameplay_height,
      uint32_t drawable_width, uint32_t drawable_height) override {
    VisualFloatScope fp_guard;
    const bool same_mission =
        identity.world_index == current_mission_identity_.world_index &&
        identity.number == current_mission_identity_.number;
    const bool had_admitted_live_mission =
        mission_world_loaded_ && same_mission && !mission_targets_refused_ &&
        !mission_targets_unusable_;
    const bool generation_valid =
        renderer_ && mission_targets_device_generation_ == device_generation_;
    const bool in_place_resize =
        world_loaded && had_admitted_live_mission && mission_targets_admitted_ &&
        !reset_pending_ && generation_valid;
    if (in_place_resize) {
      // A mission played again in its own world also comes here, after its work was
      // cleared; a resize during play has no cleared receipts.
      if (!cleared_receipts_.empty()) {
        drain();
        keep_receipts_of_textures_on_card();
      }
      if (gameplay_width > 0 && gameplay_height > 0) {
        const auto [target_w, target_h] =
            resolve_mission_target_extent(gameplay_width, gameplay_height,
                                          drawable_width, drawable_height);
        const auto result = prepare_mission_targets_sync(target_w, target_h);
        if (result == vk::Renderer::MissionTargetPrepResult::out_of_device_memory)
          return ::platform::MissionAdmission::kOutOfVideoMemory;
        failed_resize_extent_ = {};
        mission_target_width_ = gameplay_width;
        mission_target_height_ = gameplay_height;
      }
      return ::platform::MissionAdmission::kReady;
    }
    const bool mandatory_invalidated_mission =
        world_loaded && had_admitted_live_mission && !benchmark_run_ &&
        (reset_pending_ || !generation_valid || !mission_targets_admitted_);
    mission_targets_refused_ = false;
    mission_targets_unusable_ = false;
    mission_world_loaded_ = world_loaded;
    mission_targets_admitted_ = false;
    mission_targets_device_generation_ = 0;
    failed_resize_extent_ = {};
    if (!world_loaded) {
      mission_target_width_ = mission_target_height_ = 0;
      committed_mission_target_width_ = committed_mission_target_height_ = 0;
    }
    apply_mission_changed_state(identity);
    if (!world_loaded) {
      release_prepared_mission_targets_sync();
      resident_mission_targets_ = false;
      first_world_preload_pending_ = false;
      scenery_drawn_.clear();
      return ::platform::MissionAdmission::kReady;
    }
    if (renderer_ && gameplay_width > 0 && gameplay_height > 0) {
      if (reset_pending_) {
        const bool saved_world_loaded = std::exchange(mission_world_loaded_, false);
        ensure_extent();
        mission_world_loaded_ = saved_world_loaded;
      }
      const auto [target_w, target_h] =
          resolve_mission_target_extent(gameplay_width, gameplay_height,
                                        drawable_width, drawable_height);
      const auto result = prepare_mission_targets_sync(target_w, target_h);
      if (result == vk::Renderer::MissionTargetPrepResult::out_of_device_memory) {
        if (mandatory_invalidated_mission) {
          mark_mission_targets_unusable();
        } else {
          mission_targets_refused_ = true;
          surface_normals_.preload_pending = false;
          prepared_preload_pending_ = false;
          first_world_preload_pending_ = false;
          clear_producer_work(false);
          drain();
          scene_ = {};
          invalidate_scene_bindings();
          release_recycled_scenes();
          scenery_drawn_.clear();
        }
        return ::platform::MissionAdmission::kOutOfVideoMemory;
      }
      mission_targets_admitted_ = true;
      mission_targets_device_generation_ = device_generation_;
      mission_target_width_ = gameplay_width;
      mission_target_height_ = gameplay_height;
      committed_mission_target_width_ = gameplay_width;
      committed_mission_target_height_ = gameplay_height;
    }
    prepare_blast_sheets();
    prefetch_terrain_detail();
    {
      frame_trace::ScopedEvent preload_ev(frame_trace::EventKind::Scope, false,
                                          frame_trace::active_recorder(),
                                          frame_trace::kScopePreload, 1u);
      preload_mission_normal_textures();
    }
    first_world_preload_pending_ = true;
    verify_scenery_placeholder(identity, true);
    return ::platform::MissionAdmission::kReady;
  }
  void discard_pending_mission_targets() override {
    if (renderer_) {
      forget_hud();
      const auto discard = [this] { renderer_->discard_speculative_mission_targets(); };
      if (worker_)
        worker_->call(discard);
      else
        discard();
    }
    mission_target_width_ = committed_mission_target_width_;
    mission_target_height_ = committed_mission_target_height_;
    failed_resize_extent_ = {};
  }
  void release_prepared_mission_targets_sync() {
    if (!renderer_)
      return;
    forget_hud();
    const auto release = [this] { renderer_->release_prepared_mission_targets(); };
    if (worker_)
      worker_->call(release);
    else
      release();
  }
  void verify_scenery_placeholder(const ::platform::MissionIdentity& identity, bool world_loaded) {
    scenery_drawn_.clear();
    if (!scenery_placeholder_enabled_ || !world_loaded)
      return;
    std::string loaded(zcls::zbd_path());
    std::replace(loaded.begin(), loaded.end(), '\\', '/');
    if (loaded != scenery_placeholder::member)
      return;
    const auto epoch = zcls::world_source_epoch();
    std::size_t verified = 0;
    for (const auto slot : scenery_placeholder::source_request().model_slots) {
      const auto *model = zmod::model_at(static_cast<std::int32_t>(slot));
      if (model && model->world_source_asset && model->world_source_asset->world) {
        const auto &source = *model->world_source_asset->world;
        if (source.model_slot == slot && scenery_placeholder::pinned(source, epoch))
          ++verified;
      }
    }
    MW3_LOG(I, "[SCENERY_PLACEHOLDER] c1 mission world=%d number=%d binds %zu/%zu slots\n",
            int(identity.world_index), int(identity.number), verified, scenery_placeholder::replacement_count);
    if (verified != scenery_placeholder::replacement_count)
      MW3_LOG(W, "[SCENERY_PLACEHOLDER] c1 archive or slot proof unavailable; using stock scenery\n");
  }
  // Ours (#1011): starts loading the carved terrain of the world that has
  // just loaded, matched by its models' contents, so the sidecar is read
  // during the rest of the mission preparation rather than at the first
  // terrain draw. Never waits; a load still running when the mission starts
  // only makes the carved walls appear a little later.
  void prefetch_terrain_detail() const {
    if (terrain_detail_.empty())
      return;
    std::vector<cc::geometry::ModelIdentity> world;
    for (const auto &model : zmod::models().slots)
      if (model.vertices && model.polygons)
        world.push_back({model.vertices, model.count(0x14), model.count(0x10)});
    terrain_detail_.prefetch(world);
  }
  bool enhanced_campaign_lighting() const noexcept override {
    return campaign_enabled_ && base_lighting_.enabled;
  }
  void mission_changed(const ::platform::MissionIdentity &identity) override {
    VisualFloatScope fp_guard;
    mission_targets_refused_ = false;
    mission_targets_unusable_ = false;
    mission_targets_admitted_ = false;
    mission_targets_device_generation_ = 0;
    apply_mission_changed_state(identity);
    {
      frame_trace::ScopedEvent preload_ev(frame_trace::EventKind::Scope, false,
                                          frame_trace::active_recorder(),
                                          frame_trace::kScopePreload, 1u);
      preload_mission_normal_textures();
    }
    first_world_preload_pending_ = true;
  }
  void apply_mission_changed_state(const ::platform::MissionIdentity &identity) {
    VisualFloatScope fp_guard;
    missile_nozzles_.clear();  // ours (#895): no rocket outlives its mission
    missile_light_ids_.clear();
    // The same mission identity can be loaded with fresh scene resources.
    hemisphere_log_no_terrain();
    terrain_albedo_ = {};
    hemisphere_logged_ = false;
    hemisphere_measuring_ = false;
    // Drop unsubmitted CPU work before the old drain path can publish it. The
    // metadata notification restores identity after invalidation; a detached
    // renderer must never touch another receiver's queue.
    clear_producer_work(false);
    if (zvid::render3d() == this)
      zvid::producer_mission_changed(identity);
    // Drain packets queued for the previous mission before switching state.
    drain();
    keep_receipts_of_textures_on_card();
    // The workers are idle now: release the capacity that recycled Scenes (and the one drain may
    // have adopted into scene_) kept from the previous mission, so this mission's packets are not
    // charged for it.
    // clear_producer_work(false) above already dropped the unsubmitted producer Scene and the
    // pending packets (and ended any open scene state), so this only discards what drain() may
    // have adopted from the pool: a mission change never discards unflushed draws here.
    scene_ = {};
    invalidate_scene_bindings();
    release_recycled_scenes();
    local_lights_clear();
    staging_early_logged_ = false;
    staging_oversized_logged_ = false;
    staging_first_flush_pending_ = true;
    arm_test_switches_once(identity);
    const auto id = mw34::campaign::canonical_mission_id(identity.world_index,
                                                         identity.number);
    // An arena match (#507) may borrow a campaign mission's lighting for its
    // chosen time of day. Only the lighting uses the borrowed id: the mission
    // identity (terrain materials, effect lights) stays the arena map's own.
    const std::string &arena_lighting = ::platform::arena_lighting_mission();
    const std::string lighting_id = mw34::campaign::lighting_mission_id(
        id, arena_lighting, bridge_config_.daytime_lighting);
    mw34::campaign::ResolvedMissionLighting resolved{};
    if (!lighting_id.empty())
      resolved = mw34::campaign::resolve_mission_lighting(lighting_id);
    lighting_ = mw34::campaign::mission_sun_settings(
        base_lighting_, resolved, campaign_enabled_, sun_explicit_,
        environment_.get(), lighting_id);
    const bool profile_active =
        campaign_enabled_ && resolved.has_profile && resolved.environment;
    if (bridge_config_.daytime_lighting && arena_lighting.empty() &&
        profile_active && resolved.policy.inside)
      mw34::campaign::apply_daytime_interior(lighting_);
    // Ours (#997): every mission starts dry, with no water on the glass.
    world_wetness_ = 0.0f;
    world_puddles_ = 0.0f;
    wet_camera_valid_ = false;
    lightning_ = {};
    pending_canopy_update_ = {};
    canopy_reset_pending_ = true;
    rain_clock_valid_ = false;
    // Ours (#997): the campaign table's rain for an outdoor mission. The world
    // rain's own switch is the opt-in; Settings::weather_enabled is not used
    // here, because this runtime's base settings always leave it off.
    // Daytime Lighting (#1287) replaces only the light, so the rain stays the
    // loaded mission's own. An arena match keeps its borrowed mission's rain.
    const auto rain_source = arena_lighting.empty()
                                 ? mw34::campaign::resolve_mission_lighting(id)
                                 : resolved;
    campaign_rain_intensity_ = profile_active && rain_source.environment &&
                                       !rain_source.environment->is_interior
                                   ? rain_source.environment->rain_intensity
                                   : 0.0f;
    const bool sun_test_applied = mw34::sun::apply_test_override(
        lighting_, sun_test_, lighting_id, profile_active);
    lighting_.hemisphere = mw34::sun::hemisphere_mission_requested(
        hemisphere_requested_, profile_active, lighting_id);
    lighting_.hemisphere_sky_gain = hemisphere_sky_gain_;
    lighting_.hemisphere_ground_gain = hemisphere_ground_gain_;
    if (hemisphere_requested_) {
      hemisphere_lighting_id_ = lighting_id;
      const char *off_reason = nullptr;
      if (!lighting_.enabled)
        off_reason = "lighting-off";
      else if (!profile_active)
        off_reason = "no-profile";
      else if (mw34::campaign::sealed_mission(lighting_id) ||
               lighting_.sky_source ==
                   static_cast<float>(mw34::campaign::SkySource::Interior))
        off_reason = "interior";
      else if (!mission_world_loaded_)
        off_reason = "no-terrain";
      hemisphere_measuring_ = !off_reason && mission_world_loaded_;
      if (off_reason && !hemisphere_logged_) {
        MW3_LOG(I, "[HEMISPHERE] id=%s off reason=%s\n",
                lighting_id.empty() ? "(empty)" : lighting_id.c_str(), off_reason);
        hemisphere_logged_ = true;
      }
    }
    mw34::sun::hemisphere_colours(lighting_);
    display_hdr_ = sdlfe::lighting_uses_hdr(window_, display_mode_);
    if (sun_test_.enabled) {
      const auto displayed_mission_lighting =
          mw34::sun::display_ambient(lighting_, campaign_enabled_, display_hdr_);
      const char *ignored_reason = "none";
      if (!sun_test_applied) {
        if (!campaign_enabled_ || !lighting_.enabled)
          ignored_reason = "lighting-off";
        else if (!profile_active)
          ignored_reason = "inactive-profile";
        else
          ignored_reason = "unsupported-id";
      }
      MW3_LOG(
          I,
          "[SUN_TEST] id=%s status=%s reason=%s requested=(%.4f,%.4f,%.4f) "
          "strength=%.4f mission_ambient=%.4f displayed_ambient=%.4f "
          "disc_degrees=%.4f sdr_ambient_multiplier=%.4f "
          "sdr_extra_shadow_lift=%.4f\n",
          lighting_id.empty() ? "(empty)" : lighting_id.c_str(),
          sun_test_applied ? "applied" : "ignored", ignored_reason,
          sun_test_.strength, sun_test_.ambient, sun_test_.disc_width,
          lighting_.strength, lighting_.ambient,
          displayed_mission_lighting.ambient, lighting_.disc_width,
          lighting_.sdr_ambient_multiplier, lighting_.sdr_extra_shadow_lift);
    }
    if (renderer_)
      renderer_->update_lighting_settings(display_lighting());
    const bool identity_changed =
        identity.world_index != current_mission_identity_.world_index ||
        identity.number != current_mission_identity_.number;
    current_mission_identity_ = identity;
    // Only an arena's borrowed time of day goes without sun glare. Daytime Lighting
    // (#1287) also borrows a profile, but its sun belongs to the loaded mission.
    configure_lens_flare_mission(!id.empty() && arena_lighting.empty(), resolved);
    if (id != current_mission_id_ || identity_changed) {
      streamed_height_cache_.reset();
      streamed_height_cell_.reset();
      current_mission_id_ = id;
      current_mission_lighting_ = resolved;
      if (lighting_.enabled && identity.world_index >= 0 &&
          identity.number > 0 && !resolved.has_profile)
        MW3_LOG(W,
                     "[MISSION_CHANGED] warning=unknown-mission world_index=%d "
                     "number=%d; configured stock lighting restored\n",
                     identity.world_index, identity.number);
      else if (lighting_.enabled)
        MW3_LOG(
            I,
            "[MISSION_CHANGED] id=%s world_index=%d number=%d has_profile=%d\n",
            current_mission_id_.c_str(), static_cast<int>(identity.world_index),
            static_cast<int>(identity.number), resolved.has_profile ? 1 : 0);
    } else {
      current_mission_lighting_ = resolved;
    }
    preload_test_state_ = {};
    // reset_preload() clears state the render worker's packets also read. The
    // drain above already idled it; drain again here so this stays true if the
    // code between them ever queues work.
    if (worker_)
      worker_->drain();
    forget_hud();
    if (renderer_)
      renderer_->reset_preload();
  }
  void set_lab_preview_lighting(bool on) override {
    VisualFloatScope fp_guard;
    if (lab_preview_lighting_ == on)
      return;
    lab_preview_lighting_ = on;
    reset_drawn_camera_history();
    if (!renderer_)
      return;
    // Queued draws were recorded under the previous lighting; submit them first,
    // as the HDR change in begin_scene_housekeeping does.
    if (!scene_.draws.empty())
      flush();
    drain();
    reset_lens_flare_history();
    renderer_->set_lens_flare_sky(lens_flare_sky_enabled());
    renderer_->update_lighting_settings(display_lighting());
  }
  void emit_prepared_batch_for_test(const PreparedBatchDraw &draw,
                                    const ::platform::ModelDrawContext &context) {
    VisualFloatScope preserve;
    ensure_geometry_scene();
    emit_gpu_prepared(draw, context, prepared_fog());
  }
  void emit_prepared_for_test(const PreparedBatchDraw &draw,
                              const ::platform::ModelDrawContext &context,
                              std::size_t batch_count = 1) {
    VisualFloatScope preserve;
    ensure_geometry_scene();
    ::platform::CpuDrawDiagnostic cpu_diagnostic = context.cpu_diagnostic;
    for (std::size_t index = 0; index < batch_count; ++index)
      emit_prepared(draw, context, cpu_diagnostic);
  }
  testing::NativeAlphaTestState native_alpha_state_for_test() {
    drain();
    return {renderer_->native_alpha_pipeline_creations_for_test(),
            renderer_->native_hypot_contract_checks_for_test(), renderer_->native_alpha_ready(),
            renderer_->native_alpha_scene_pipelines_for_test()};
  }
  void warm_scene_pipelines_for_test() { warm_scene_pipelines(); }
  void set_native_alpha_storage_limit_for_test(std::size_t bytes) {
    drain();
    renderer_->set_native_alpha_storage_limit_for_test(bytes);
  }
  void set_native_hypot_contract_for_test(std::optional<bool> qualified) {
    drain();
    renderer_->set_native_hypot_contract_for_test(qualified);
  }
  void set_screen_2d_capacity_for_test(std::size_t max_records) {
    screen_2d_capacity_ = max_records;
  }
  void set_screen_2d_pipeline_unavailable_for_test(bool unavailable) {
    screen_2d_pipeline_unavailable_for_test_ = unavailable;
  }
  void set_screen_2d_rounding_unsupported_for_test(bool independence) {
    drain();
    renderer_->set_screen_2d_rounding_unsupported_for_test(independence);
  }
  void set_decal_picture_reader_for_test(testing::DecalPictureReader reader) {
    decal_picture_reader_ = std::move(reader);
  }
  void set_skin_cache_budget_for_test(std::size_t bytes) const {
    prepared_.set_skin_cache_budget_for_test(bytes);
  }
  // Skin slots waiting for retire_skin_textures: queued stale slots plus slots
  // whose texture set no longer has an owner.
  std::size_t pending_skin_retirements_for_test() const {
    std::size_t pending = retiring_skin_textures_.size();
    for (const auto &[image, owner] : prepared_skin_owners_)
      if (owner.expired())
        ++pending;
    for (const auto &[image, owner] : prepared_skin_normal_owners_)
      if (owner.expired()) ++pending;
    return pending;
  }
  std::array<float, 6> last_model_projection_for_test() const {
    for (auto draw = scene_.draws.rbegin(); draw != scene_.draws.rend(); ++draw)
      if (draw->model)
        return draw->model->projection;
    throw std::runtime_error("No model draw in the producer scene");
  }
  bool display_lighting_is_stock_for_test() const {
    const auto shown = display_lighting();
    const auto stock = mw34::sun::display_ambient(base_lighting_, campaign_enabled_, display_hdr_);
    return shown.color == stock.color && shown.ambient_color == stock.ambient_color &&
           shown.sky_tint == stock.sky_tint && shown.haze_color == stock.haze_color &&
           shown.sky_active == stock.sky_active && shown.haze_active == stock.haze_active &&
           shown.strength == stock.strength && shown.ambient == stock.ambient;
  }
  std::optional<std::array<float, 3>> displayed_ground_albedo_for_test() const {
    const auto shown = display_lighting();
    if (!shown.hemisphere)
      return std::nullopt;
    return shown.ground_albedo;
  }
  void select_prepared_assets(const sdlfe::CoreCriticalAssets &assets) override {
    drain();
    // The ended session's scene, skins and poses refer to the models about to change.
    reset_scene_resources();
    const auto selected = sanitize_prepared_assets(assets);
    prepared_.select(selected, assets.materials);
    // The models kept aside use part of the picture memory allowed, so one can be left out that would
    // have fitted in a new process.
    if (!prepared_.holds_all(selected))
      throw std::runtime_error("not every prepared model could be loaded beside the earlier ones");
    // A renderer made without models has no pipelines for them, and cannot get them later.
    if (renderer_ && !prepared_.empty() && !renderer_->gpu_models())
      throw std::runtime_error("this renderer was started without prepared models");
  }
  void reset_scene_resources() override {
    forget_hud();
    // Clear pending preload before the empty mission callback so scene teardown
    // does not warm old mission textures right before resetting them.
    surface_normals_.preload_pending = false;
    prepared_preload_pending_ = false;
    // Reset the owned mission identity/result via the callback with the empty
    // identity before the scene resources are reset. The torn-down world no
    // longer gates local lights on (non-campaign maps rely on this flag).
    mission_world_loaded_ = false;
    mission_targets_refused_ = false;
    mission_targets_unusable_ = false;
    mission_targets_admitted_ = false;
    mission_targets_device_generation_ = 0;
    mission_target_width_ = mission_target_height_ = 0;
    resident_mission_targets_ = false;
    resident_frontend_ = false;
    failed_resize_extent_ = {};
    mission_changed(::platform::MissionIdentity{});
    release_prepared_mission_targets_sync();
    first_world_preload_pending_ = false;
    prepared_preload_pending_ = true;
    reset_pending_ = true;
    invalidate_blast_sheets_readiness("renderer-reset");
    prepared_.clear_skin_cache();
    if (thor_shot_observer_)
      thor_shot_observer_->reset();
    retire_skin_textures();
    release_cockpit_picture_textures();
    ++group_load_epoch_;
    cpu_census_.reset_identity_cache();
    prepared_bone_history_.clear();
    for (const auto &[index, handle] : surface_normal_textures_)
      textures_.at(handle) = {};
    surface_normal_textures_.clear();
    retired_page_loads_ += surface_normals_.cache.page_loads;  // the health line's session total
    surface_normals_ = SurfaceNormalState{};
    forget_surface_answers();
    deferred_material_binding_.reset();
    native_context_ = {};
    logged_first_normal_trace_ = false;
    if (bridge_config_.trace_native_bindings)
      MW3_LOG(I,
                   "[SURFACE_EPOCH_RESET] epoch=%llu decoded_bytes=%llu "
                   "normal_handles=%zu\n",
                   (unsigned long long)group_load_epoch_,
                   (unsigned long long)surface_normals_.cache.world_bytes,
                   surface_normal_textures_.size());
  }

  ~FrameRenderer() override {
    thor_shot_observer_.reset();
    frame_trace::ScopedEvent teardown_ev(frame_trace::EventKind::Scope, false,
                                         frame_trace::active_recorder(),
                                         frame_trace::kScopeTerminalTeardown, 0u);
    hemisphere_log_no_terrain();
    try {
      detach_editor();
    } catch (...) {
      MW3_LOG(E, "Core editor detach failed during renderer shutdown\n");
      std::fflush(stderr);
      sdlfe::log::drain();  // the line above into mw3.log before _Exit (log.h)
      std::_Exit(3);
    }
    try {
      drain();
      forget_hud();
    } catch (const std::exception &error) {
      MW3_LOG(W, "Core Critical render worker shutdown: %s\n",
                   error.what());
    }
    local_lights_report();
    if (worker_) {
      worker_->stop();
      const auto statistics = worker_->statistics();
      MW3_LOG(
          I,
          "Render worker: %zu submitted, %zu completed, %zu peak jobs, "
          "%zu peak bytes, %zu producer waits\n",
          statistics.submitted, statistics.completed, statistics.peak_jobs,
          statistics.peak_bytes, statistics.waits);
      MW3_LOG(I,
                   "Local light staging: peak %zu bytes of %zu, %zu early completions, "
                   "%zu oversized packets\n",
                   staging_peak_bytes_, local_staging_budget_, staging_early_completions_,
                   staging_oversized_packets_);
      worker_.reset(); // All later summary reads and destruction belong to this
                       // thread.
    }
    if (cpu_profile_) {
      const double milliseconds = 1000.0 / SDL_GetPerformanceFrequency();
      MW3_LOG(I,
                   "CPU renderer profile (includes warmup): %llu presents, "
                   "%llu GPU sharp draws, "
                   "%llu render calls, render %.4f ms, "
                   "transport %.4f ms\n",
                   static_cast<unsigned long long>(presented_frames_.load()),
                   static_cast<unsigned long long>(gpu_sharp_draws_),
                   static_cast<unsigned long long>(render_calls_),
                   render_ticks_ * milliseconds,
                   transport_ticks_ * milliseconds);
      const auto &models = prepared_.cpu_statistics();
      MW3_LOG(I,
                   "CPU prepared profile (includes warmup, nested intervals): "
                   "%llu calls, "
                   "selection %.4f ms, retarget %.4f ms, deform %.4f ms, "
                   "emission %.4f ms, TL append %.4f ms\n",
                   static_cast<unsigned long long>(models.calls),
                   models.selection_ticks * milliseconds,
                   models.retarget_ticks * milliseconds,
                   models.deform_ticks * milliseconds,
                   prepared_emit_ticks_ * milliseconds,
                   append_ticks_ * milliseconds);
      if (worker_render_ticks_ || worker_present_ticks_)
        MW3_LOG(I,
                     "CPU worker profile: render %.4f ms, present %.4f ms\n",
                     worker_render_ticks_ * milliseconds,
                     worker_present_ticks_ * milliseconds);
      MW3_LOG(I,
                   "CPU prepared vertices: %llu vertices, stage %.4f ms, "
                   "assembly %.4f ms\n",
                   static_cast<unsigned long long>(prepared_cpu_.vertices),
                   prepared_cpu_.stage_ticks * milliseconds,
                   prepared_cpu_.assembly_ticks * milliseconds);
    }
    if (geometry_mode_ != cc::geometry::Mode::legacy)
      MW3_LOG(
          I,
          "Prepared geometry: %llu GPU vertices, %llu reference CPU vertices, "
          "%llu early models, %llu CPU fallback batches\n",
          (unsigned long long)gpu_prepared_vertices_,
          (unsigned long long)prepared_reference_vertices_,
          (unsigned long long)early_prepared_models_,
          (unsigned long long)prepared_cpu_fallback_batches_);
    if (geometry_mode_ != cc::geometry::Mode::legacy) {
      MW3_LOG(
          I,
          "Geometry handoff: %llu submitted models, %llu CPU vertex "
          "preparations skipped, %llu CPU polygon preparations skipped, %llu "
          "unsupported models, %llu CPU 3D draw calls observed\n",
          (unsigned long long)geometry_statistics_.submitted_models,
          (unsigned long long)geometry_statistics_.skipped_vertices,
          (unsigned long long)geometry_statistics_.skipped_polygons,
          (unsigned long long)geometry_statistics_.unsupported_models,
          (unsigned long long)geometry_statistics_.cpu_draw_calls);
      MW3_LOG(I, "[GPU_TRANSPARENT] pieces=%llu\n",
              (unsigned long long)geometry_statistics_.transparent_gpu_pieces);
      const auto memory = renderer_->native_alpha_arena_memory();
      MW3_LOG(I, "[GPU_ALPHA_MEMORY] snapshot_bytes=%zu snapshot_peak_bytes=%zu "
                 "arena_live_bytes=%llu arena_peak_bytes=%llu arena_slot_bytes=%llu slots=%zu\n",
              sorted_texture_memory_->live.load(), sorted_texture_memory_->peak.load(),
              (unsigned long long)memory[0], (unsigned long long)memory[1],
              (unsigned long long)memory[2], renderer_->scene_slot_count());
      const auto alpha = renderer_->native_alpha_counters();
      MW3_LOG(I, "[GPU_ALPHA] fence_waits=%llu host_readbacks=%llu models=%llu batches=%llu\n",
              (unsigned long long)alpha[0], (unsigned long long)alpha[1],
              (unsigned long long)alpha[2], (unsigned long long)alpha[3]);
      ::sdlfe::log::line(
          ::sdlfe::log::Level::info,
          "Geometry screen-2D GPU: batches=%llu primitives=%llu "
          "(canvas-rectangle=%llu canvas-stroke=%llu hud-panel=%llu tint-quad=%llu) "
          "fallbacks=%llu; sharp_cpu_canvas_draws=%llu\n",
          (unsigned long long)geometry_statistics_.screen_2d.batches,
          (unsigned long long)geometry_statistics_.screen_2d.total_primitives,
          (unsigned long long)geometry_statistics_.screen_2d.canvas_rectangles,
          (unsigned long long)geometry_statistics_.screen_2d.canvas_strokes,
          (unsigned long long)geometry_statistics_.screen_2d.hud_panels,
          (unsigned long long)geometry_statistics_.screen_2d.tint_quads,
          (unsigned long long)geometry_statistics_.screen_2d.fallbacks,
          (unsigned long long)geometry_statistics_.sharp_cpu_canvas_draws);
      const auto census = cpu_census_.snapshot();
      ::sdlfe::log::line(
          ::sdlfe::log::Level::info,
          "Geometry CPU census (cumulative primary-reason invocations): "
          "models=%llu draws=%llu interned_names=%zu%s\n",
          (unsigned long long)census.total_models,
          (unsigned long long)census.total_draws,
          census.interned_names,
          census.name_table_capped ? " (capped)" : "");
      std::vector<const cc::geometry::CpuReasonSummary *> observed;
      std::string unobserved;
      for (std::size_t index = 1; index < cc::geometry::kCpuReasonCount; ++index) {
        const auto &entry = census.reasons[index];
        if (entry.models || entry.draws) {
          observed.push_back(&entry);
        } else {
          if (!unobserved.empty())
            unobserved += ", ";
          unobserved += cc::geometry::cpu_reason_name(entry.reason);
        }
      }
      std::sort(observed.begin(), observed.end(),
                [](const cc::geometry::CpuReasonSummary *left,
                   const cc::geometry::CpuReasonSummary *right) {
                  if (left->draws != right->draws)
                    return left->draws > right->draws;
                  if (left->models != right->models)
                    return left->models > right->models;
                  return cc::geometry::cpu_reason_index(left->reason) <
                         cc::geometry::cpu_reason_index(right->reason);
                });
      for (const auto *entry : observed) {
        std::string top;
        for (const auto &item : entry->top_names) {
          if (!top.empty())
            top += ", ";
          top += item.name;
          top += ":";
          top += std::to_string(item.draws);
          top += "d/";
          top += std::to_string(item.models);
          top += "m";
        }
        // Destructor only, once per renderer lifetime.
        // MW3_LOG's per-call-site limiter would drop rows after the tenth.
        ::sdlfe::log::line(
            ::sdlfe::log::Level::info,
            "  [CPU_GEOMETRY] reason=%s models=%llu draws=%llu top=[%s]\n",
            cc::geometry::cpu_reason_name(entry->reason),
            (unsigned long long)entry->models,
            (unsigned long long)entry->draws,
            top.c_str());
      }
      if (!unobserved.empty())
        ::sdlfe::log::line(::sdlfe::log::Level::info,
                           "  [CPU_GEOMETRY] unobserved=[%s]\n", unobserved.c_str());
    }
    if (!terrain_detail_.empty())
      MW3_LOG(I, "[TERRAIN-DETAIL] %llu successful terrain detail lookups; %zu available refined models; %llu GPU model draws (all models)\n",
              (unsigned long long)terrain_detail_models_, terrain_detail_.model_count(),
              (unsigned long long)geometry_statistics_.submitted_models);
    const auto quality = quality_statistics();
    MW3_LOG(
        I,
        "%s: %llu draws, %llu resident presents, %llu FXAA passes, %llu AF "
        "samplers, %llu mip "
        "levels\n",
        driver_name(),
        static_cast<unsigned long long>(retired_draws_ + renderer_->draws),
        static_cast<unsigned long long>(retired_presents_ +
                                        renderer_->resident_presents),
        static_cast<unsigned long long>(quality.fxaa_passes),
        static_cast<unsigned long long>(quality.anisotropic_samplers),
        static_cast<unsigned long long>(quality.mip_levels));
    // Soft sprite edges (#892): depth copies over the whole run, including
    // renderers retired by a resize or a mission change.
    MW3_LOG(I, "[SOFT_EDGES] depth_copies=%llu\n",
            static_cast<unsigned long long>(retired_soft_depth_copies_ +
                                            renderer_->soft_depth_copy_count));
    // Modern big blasts (#939): how many the renderer found over the run.
    MW3_LOG(I, "[BLASTS] found=%llu\n", static_cast<unsigned long long>(blast_tracker_.found()));
    for (const auto &[look, stats] : blast_tracker_.looks())
      MW3_LOG(I, "[BLAST_LOOKS] reach=%.1f strength=%.3f sprites=%llu largest_radius=%.2f\n",
              look.first, look.second, static_cast<unsigned long long>(stats.sprites),
              stats.largest_radius);
    // Which effect scripts the game started, so each death can be matched to a
    // blast type (mech3/blast.cpp, blast_type_for).
    for (const auto &[name, count] : effect_scripts_)
      MW3_LOG(I, "[EFFECT_SCRIPTS] %s started=%llu\n", name.c_str(),
              static_cast<unsigned long long>(count));
    const auto assets = asset_statistics();
    if (lighting_.normals)
      MW3_LOG(
          I,
          "World normal pages: %llu decoded bytes, %llu peak decoded bytes, "
          "%llu loaded pages, %llu page reads (536870912-byte limit)\n",
          (unsigned long long)assets.world_normal_decoded_bytes,
          (unsigned long long)assets.world_normal_peak_decoded_bytes,
          (unsigned long long)assets.world_normal_loaded_pages,
          (unsigned long long)assets.world_normal_page_loads);
    const auto &cache = prepared_draw_cache_.statistics();
    if (cache.hits || cache.misses || cache.bypasses)
      MW3_LOG(I,
                   "Prepared staging cache: %llu hits, %llu misses, %llu "
                   "bypasses, %zu bytes\n",
                   (unsigned long long)cache.hits,
                   (unsigned long long)cache.misses,
                   (unsigned long long)cache.bypasses, cache.bytes);
    if (assets.prepared_batches || assets.named_textures)
      MW3_LOG(
          I,
          "Prepared visuals: %llu batches, %llu GPU model draws, %llu "
          "CPU-clipped "
          "triangles, %llu named texture uploads\n",
          static_cast<unsigned long long>(assets.prepared_batches),
          static_cast<unsigned long long>(assets.gpu_model_draws),
          static_cast<unsigned long long>(assets.cpu_clipped_triangles),
          static_cast<unsigned long long>(assets.named_textures));
    if (prepared_.skin_texture_loads() > 0 || prepared_.skin_cache_evictions() > 0)
      MW3_LOG(
          I,
          "Prepared skins: %zu loads, %zu evictions, %zu bytes (budget %zu)\n",
          prepared_.skin_texture_loads(), prepared_.skin_cache_evictions(),
          prepared_.skin_cache_bytes(), prepared_.skin_cache_budget());
    if (lighting_.enabled)
      MW3_LOG(
          I,
          "Prepared materials: %llu per-pixel draws, %llu normal-map draws\n",
          static_cast<unsigned long long>(assets.lit_draws),
          static_cast<unsigned long long>(assets.normal_draws));
    if (bridge_config_.parallax_materials) {
      const char *quality_label =
          bridge_config_.parallax_quality == 1U ? "low" : "high";
      MW3_LOG(
          I,
          "Parallax occlusion mapping (%s): %llu draws, %llu height uploads "
          "(%llu bytes), %llu cache hits, %llu retired\n",
          quality_label,
          static_cast<unsigned long long>(
              renderer_ ? renderer_->height_draws : 0ULL),
          static_cast<unsigned long long>(
              renderer_ ? renderer_->height_uploads : 0ULL),
          static_cast<unsigned long long>(
              renderer_ ? renderer_->height_uploaded_bytes : 0ULL),
          static_cast<unsigned long long>(
              renderer_ ? renderer_->height_cache_hits : 0ULL),
          static_cast<unsigned long long>(
              renderer_ ? renderer_->height_retired_images : 0ULL));
    }
    cc_mw3_re::platform::unregister_window_handle(native_window_);
  }

  void capture_next(const char *path) override { capture_path_ = path; }
  // Ours (#781): detail time belongs to presentation, never the held guest timer.
  void set_photo_time_hold(bool held) override {
    if (benchmark_run_ && benchmark_run_->armed()) return;
    // The wall-clock conversion raises FE_INEXACT on the guest thread.
    VisualFloatScope fp_guard;
    const double wall_seconds = bridge_config_.detail_fixed_time ? 0.0 :
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    photo_detail_time_.hold(held, wall_seconds);
  }
  // Always known here: set_viewport keeps it, so true (Render3D::viewport's false means unknown).
  bool viewport(int *x, int *y, int *width, int *height) const override {
    *x = viewport_[0];
    *y = viewport_[1];
    *width = viewport_[2];
    *height = viewport_[3];
    return true;
  }
  void set_viewport(int x, int y, int width, int height) override {
    if (width < 1 || height < 1) {
      throw std::runtime_error("Invalid mw3-re viewport");
    }
    viewport_ = {x, y, width, height};
  }

  bool supports_gpu_menu_ripple() const override { return true; }
  void prepare_menu_ripple() override {
      require_producer_live();
      const auto prepare = [this] {
          try {
              renderer_->prepare_menu_ripple();
              return std::exception_ptr{};
          } catch (...) {
              return std::current_exception();
          }
      };
      const auto failure = worker_ ? worker_->call(prepare) : prepare();
      if (failure)
          std::rethrow_exception(failure);
  }
  void apply_menu_ripple(const sdlfe::MenuRipplePass &pass) override {
      require_producer_live();
      ensure_extent();
      flush();
      for (float value : {pass.center_x, pass.center_y, pass.scale_x, pass.scale_y, pass.inner,
                          pass.outer, pass.amplitude, pass.wavelength, pass.phase, pass.clip_left,
                          pass.clip_top, pass.clip_right, pass.clip_bottom})
          if (!std::isfinite(value))
              return;
      if (viewport_[2] <= 0 || viewport_[3] <= 0 || pass.scale_x <= 0.f || pass.scale_y <= 0.f ||
          pass.outer <= 0.f || pass.outer <= pass.inner || pass.wavelength <= 0.f)
          return;
      vk::MenuRipplePass vk_pass;
      vk_pass.center_u = (pass.center_x - viewport_[0]) / viewport_[2];
      vk_pass.center_v = (pass.center_y - viewport_[1]) / viewport_[3];
      vk_pass.scale_u = pass.scale_x / viewport_[2];
      vk_pass.scale_v = pass.scale_y / viewport_[3];
      vk_pass.inner = pass.inner;
      vk_pass.outer = pass.outer;
      vk_pass.amplitude = pass.amplitude;
      vk_pass.wavelength = pass.wavelength;
      vk_pass.phase = pass.phase;
      vk_pass.has_clip = pass.has_clip;
      vk_pass.clip_u0 = (pass.clip_left - viewport_[0]) / viewport_[2];
      vk_pass.clip_v0 = (pass.clip_top - viewport_[1]) / viewport_[3];
      vk_pass.clip_u1 = (pass.clip_right - viewport_[0]) / viewport_[2];
      vk_pass.clip_v1 = (pass.clip_bottom - viewport_[1]) / viewport_[3];
      if (worker_)
          worker_->post([this, vk_pass] { renderer_->apply_menu_ripple(vk_pass); },
                        sizeof(vk_pass));
      else
          renderer_->apply_menu_ripple(vk_pass);
  }

  std::uint64_t hud_serial_ = 0;
  std::uint64_t hud_active_ = 0;
  std::uint64_t hud_device_ = 0;
  bool hud_used_ = false;
  std::vector<vk::TextureRef> hud_set_;

  std::uint64_t hud_expiring_ = 0;
  void forget_hud() {
    hud_expiring_ = 0;
    const auto id = std::exchange(hud_active_, 0);
    if (!id)
      return;
    hud_set_.clear();
    hud_used_ = false;
    if (worker_)
      worker_->call([this, id] { renderer_->retire_hud(id); });
    else
      renderer_->retire_hud(id);
  }
  void prepare_canvas_textures(const std::vector<int32_t> &handles) override {
    prepare_canvas_impl(handles, false);
  }

  void prepare_hud_textures(const std::vector<int32_t> &handles) override {
    prepare_canvas_impl(handles, worker_ && !reset_pending_ && !mission_targets_unusable_ &&
                                     !handles.empty() && handles.size() <= 64);
  }

  void prepare_canvas_impl(const std::vector<int32_t> &handles, bool hud) {
    if (hud_expiring_) {
      forget_hud();
    }
    std::vector<vk::TextureRef> references;
    for (const auto handle : handles) {
      auto &entry = textures_.at(handle);
      // The HUD and menus draw into these every frame, so they are counted
      // apart and never stored at 16 bits (#518).
      entry.source = vk::TextureSource::canvas;
      if (!entry.has_content() || !entry.width || !entry.height)
        hud = false;
      references.push_back({std::uint64_t(handle) * 2 + 2,
                            entry.version,
                            entry.width,
                            entry.height,
                            vk::TexFormat::rgba8888,
                            {},
                            {},
                            entry.source});
    }
    // The reservation covers storage only. Content versions still flow through bind_texture.
    if (hud && hud_active_ && hud_device_ == device_generation_ &&
        hud_set_.size() == references.size() &&
        std::equal(hud_set_.begin(), hud_set_.end(), references.begin(), references.end(),
                   [](const vk::TextureRef &a, const vk::TextureRef &b) {
                     return a.key == b.key && a.width == b.width && a.height == b.height;
                   })) {
      worker_->require_running();
      hud_used_ = true;
      return;
    }
    forget_hud();

    const auto id = hud ? ++hud_serial_ : 0;
    bool reserved = false;

    const auto prepare = [this, id, &references, &reserved] {
      try {
        renderer_->prepare_canvas_textures(references);
        reserved = id && renderer_->reserve_hud(id, references);
        return std::exception_ptr{};
      } catch (...) {
        return std::current_exception();
      }
    };

    const auto failure = worker_ ? worker_->call(prepare) : prepare();
    if (failure)
      std::rethrow_exception(failure);

    if (reserved) {
      hud_set_ = std::move(references);
      hud_device_ = device_generation_;
      hud_active_ = id;
      hud_used_ = true;
    }
  }

  int32_t create_texture(int width, int height, const uint8_t *rgba,
                         uint8_t) override {
    return create_sourced_texture(width, height, rgba, vk::TextureSource::guest);
  }

  void update_texture(int32_t handle, int width, int height,
                      const uint8_t *rgba) override {
    auto &entry = textures_.at(handle);
    // Refresh from the original texel producer on every upload. An arbitrary
    // RGBA update has no authenticated 16-bit source identity and must not keep
    // a normal binding merely because it reuses the same renderer handle.
    mw34::materials::SurfaceKey source_key{};
    mw34::materials::get_active_surface_key(&source_key);
    std::vector<uint32_t> replacement;
    if (entry.replacement) {
      if (!rgba || unsigned(width) != entry.source_width ||
          unsigned(height) != entry.source_height)
        throw std::runtime_error(
            "Named texture reload changed its source dimensions");
      replacement = image_pixels(*entry.replacement, rgba, entry.source_width,
                                 entry.source_height);
      rgba = reinterpret_cast<const uint8_t *>(replacement.data());
      width = int(entry.width);
      height = int(entry.height);
      ++named_textures_;
    }
    if (!rgba || unsigned(width) != entry.width ||
        unsigned(height) != entry.height) {
      throw std::runtime_error("Invalid mw3-re texture upload");
    }
    if (entry.scene_index != no_binding || entry.sharp_index != no_binding) {
      flush();
    }
    // The 16-bit storage format comes from the upload key around this call.
    // Only zvid's create_texture and reload_texture set one, keyed by
    // zvid::upload_format; the HUD, movies, menu images and the held frame
    // upload with none and stay RGBA8. Anything that sets a key promises that
    // the texels are exactly its format widened, since the card keeps only
    // that format's bits.
    entry.prepared_image = nullptr;
    entry.prepared_normal = nullptr;
    entry.world_normal = -1;
    entry.world_normal_reloaded = false;
    entry.pack16 = content_pack16(entry, source_key);
    entry.pixels.store(reinterpret_cast<const std::uint32_t *>(rgba),
                       std::size_t(width) * height, entry.pack16);
    publish_texture_update(handle, source_key);
  }

  int32_t create_named_texture(const char *name, int width, int height,
                               const uint8_t *rgba, uint8_t type) override {
    mw34::materials::SurfaceKey active_key{};
    mw34::materials::get_active_surface_key(&active_key);
    const auto *replacement = prepared_.named_texture(name);
    if (!replacement) {
      int32_t handle = create_texture(width, height, rgba, type);
      auto &entry = textures_[handle];
      if (name)
        entry.name = name;
      entry.surface_key = active_key;
      entry.group_load_epoch = group_load_epoch_;
      return handle;
    }
    if (!rgba || width <= 0 || height <= 0)
      throw std::runtime_error("Invalid named texture input");
    const auto pixels =
        image_pixels(*replacement, rgba, unsigned(width), unsigned(height));
    const auto handle =
        create_texture(int(replacement->width), int(replacement->height),
                       reinterpret_cast<const uint8_t *>(pixels.data()), type);
    auto &entry = textures_[handle];
    entry.replacement = replacement;
    // create_texture's upload read the game's key before this was marked a
    // replacement; the texels are image_pixels' RGB565 (#518).
    entry.pack16 = content_pack16(entry, active_key);
    entry.source_width = unsigned(width);
    entry.source_height = unsigned(height);
    if (name)
      entry.name = name;
    entry.surface_key = active_key;
    entry.group_load_epoch = group_load_epoch_;
    ++named_textures_;
    return handle;
  }

  void release_texture(int32_t handle) override {
    auto &entry = textures_.at(handle);
    if (entry.scene_index != no_binding || entry.sharp_index != no_binding) {
      flush();
    }
    if (hud_active_ && std::any_of(hud_set_.begin(), hud_set_.end(), [handle](const auto& ref) { return ref.key == std::uint64_t(handle) * 2 + 2; })) {
      forget_hud();
    }
    entry = {};
  }

  void clear(bool color, uint8_t red, uint8_t green, uint8_t blue) override {
    ensure_extent();
    if (mission_targets_unusable_)
      return;
    if (color && lighting_.enabled && lighting_.suppress_sky)
      append_clear(true, 0, 0, 0);
    else
      append_clear(color, red, green, blue);
  }

  void set_fog_color(uint8_t red, uint8_t green, uint8_t blue) override {
    fog_ = {red / 255.0f, green / 255.0f, blue / 255.0f};
  }
  void begin_scene() override {
    frame_trace::ScopedEvent scene_begin_ev(frame_trace::EventKind::DrawPrep, false,
                                            frame_trace::active_recorder(),
                                            frame_trace::kDrawPrepSceneBegin, 0u);
    if (mission_targets_unusable_)
      return;
    begin_scene_housekeeping();
    if (mission_targets_unusable_)
      return;
    // HUD source textures update during play. Bulk warmup belongs to loading
    // and this first world scene, after late player and IA assets arrive.
    if (first_world_preload_pending_ && !mission_targets_refused_ &&
        !frontend_canvas_scope_) {
      frame_trace::ScopedEvent preload_ev(frame_trace::EventKind::Scope, false,
                                          frame_trace::active_recorder(),
                                          frame_trace::kScopePreload, 0u);
      prepared_preload_pending_ = true;
      if (lighting_.normals)
        surface_normals_.preload_pending = true;
      preload_mission_normal_textures();
      warm_scene_pipelines();
      log_mission_texture_memory();
      first_world_preload_pending_ = false;
    }
    local_lights_begin();
  }
  void begin_canvas_scene() override {
    if (mission_targets_unusable_)
      return;
    begin_scene_housekeeping();
    if (mission_targets_unusable_)
      return;
    // Finish the preceding world's packets before dropping its snapshot. A
    // canvas has no world projection, but observed effects must survive it.
    local_active_ = false;
    local_native_.clear();
  }
  void end_scene() override {
    frame_trace::ScopedEvent scene_end_ev(frame_trace::EventKind::DrawPrep, false,
                                          frame_trace::active_recorder(),
                                          frame_trace::kDrawPrepSceneEnd, 0u);
    if (mission_targets_unusable_) {
      scene_ = {};
      local_active_ = false;
      return;
    }
    // If any draws have already reached the renderer, keep the same fill
    // for the rest of this scene and publish its sample for the next one.
    const bool publish_after_submission = hemisphere_scene_submitted_;
    if (hemisphere_requested_ && !publish_after_submission)
      hemisphere_finish_scene();
    flush();
    complete_local_light_packets();
    local_active_ = false;
    if (hemisphere_requested_ && publish_after_submission)
      hemisphere_finish_scene();
  }

  void begin_gameplay_world() override {
    if (mission_targets_unusable_)
      return;
    // Reduced world rendering, temporal inputs and Night Visibility need the
    // gameplay boundary in every lighting mode. At 100% with temporal off, only
    // flare composition defers implicit FXAA past the tint.
    if (!bridge_config_.lens_flare && bridge_config_.world_scale_percent >= 100 &&
        !bridge_config_.temporal_inputs && bridge_config_.night_visibility_gain == 1.f)
      return;
    require_producer_live();
    // A scene reset retires the backend at the next extent check.
    if (reset_pending_)
      ensure_extent();
    if (mission_targets_unusable_)
      return;
    pending_flare_view_.reset();
    const bool temporal_active = drawn_camera_frame_.active();
    submit_renderer_step([this, temporal_active] {
      renderer_->begin_gameplay_world(temporal_active);
    });
    gameplay_frame_ = true;
  }

  void end_gameplay_world() override {
    if (mission_targets_unusable_) {
      gameplay_frame_ = false;
      return;
    }
    if (!gameplay_frame_ || producer_failed_)
      return;
    // Without the render thread, AMD's code runs here on the game's own thread.
    VisualFloatScope float_scope;
    // Spectator frames may skip camera_draw_flares entirely.
    if (bridge_config_.lens_flare)
      draw_pending_lens_flares();
    flush();
    complete_local_light_packets();
    // FSR needs this frame's cameras before the HUD, ahead of end_drawn_frame().
    std::optional<mw34::temporal::DrawnFrame::Packet> cameras;
    if (bridge_config_.fsr && drawn_camera_frame_.active())
      cameras = drawn_camera_frame_.prepare();
    submit_renderer_step(
        [this, cameras = std::move(cameras)] { renderer_->end_gameplay_world(cameras); });
  }

  void capture_zoom_flare_depth(bool before_zoom, const ::platform::ProducerRect &rect) override {
    if (mission_targets_unusable_ || !bridge_config_.lens_flare || !gameplay_frame_ ||
        !pending_flare_view_ || producer_failed_ ||
        rect.width <= 0 || rect.height <= 0)
      return;
    const auto &canvas = pending_flare_view_->view.canvas;
    const auto first =
        mw34::flare::framebuffer_point({float(rect.x), float(rect.y)}, canvas, {1, 1});
    const auto last = mw34::flare::framebuffer_point(
        {float(rect.x) + rect.width, float(rect.y) + rect.height}, canvas, {1, 1});
    const std::array<float, 4> bounds{first.x, first.y, last.x, last.y};
    flush();
    complete_local_light_packets();
    submit_renderer_step(
        [this, before_zoom, bounds] { renderer_->capture_zoom_flare_depth(before_zoom, bounds); });
  }

  bool supports_gpu_screen_2d() const noexcept override {
    return geometry_mode_ == cc::geometry::Mode::partial ||
           geometry_mode_ == cc::geometry::Mode::gpu;
  }

  cc::geometry::Screen2DSubmission submit_screen_2d(
      const cc::geometry::Screen2DRecord *records, std::size_t count,
      const DrawState &state, cc::geometry::CpuReason family,
      const cc::geometry::Screen2DClip &clip = {}, bool hud_canvas = false) override {
    if (!supports_gpu_screen_2d())
      return cc::geometry::Screen2DSubmission::unsupported;
    VisualFloatScope float_scope;
    require_producer_live();
    if (mission_targets_unusable_ || suppress_model_draws_)
      return cc::geometry::Screen2DSubmission::submitted;
    if (!records || count == 0)
      return cc::geometry::Screen2DSubmission::submitted;
    if (state.blend && state.unsupported_blend)
      throw std::runtime_error(
          "Unsupported MW3 alpha blend factor pair: SRCBLEND=" +
          std::to_string(state.source_blend) + " DESTBLEND=" +
          std::to_string(state.destination_blend));

    const auto reject_or_fallback = [&](const char *detail) {
      if (geometry_mode_ == cc::geometry::Mode::gpu) {
        std::string message = "Strict GPU geometry: GPU 2D submission failed (reason=";
        message += cc::geometry::cpu_reason_name(family);
        message += ", detail=";
        message += detail;
        message += ")";
        throw std::runtime_error(message);
      }
      ++geometry_statistics_.screen_2d.fallbacks;
      return cc::geometry::Screen2DSubmission::fallback;
    };

    if (state.wireframe)
      return reject_or_fallback("wireframe-unsupported");
    if (state.texture >= 0)
      return reject_or_fallback("textured-draw-unsupported");
    if (screen_2d_pipeline_unavailable_for_test_ || !renderer_)
      return reject_or_fallback("pipeline-unavailable");
    if (const char *reason = renderer_->screen_2d_unavailable_reason())
      return reject_or_fallback(reason);

    const auto first_kind = cc::geometry::screen_2d_kind(records[0]);
    const std::uint32_t vertex_count =
        cc::geometry::screen_2d_vertex_count(first_kind, records[0].segment_count,
                                             records[0].kind_flags);
    if (vertex_count == 0u)
      return reject_or_fallback("invalid-primitive");
    if (first_kind == cc::geometry::Screen2DKind::stroke_circle) {
      const std::uint32_t segments = records[0].segment_count;
      if (segments < 16u || segments > 16384u || (segments % 4u) != 0u ||
          count != 3u * segments)
        return reject_or_fallback("invalid-circle-segments");
    }
    for (std::size_t index = 1; index < count; ++index) {
      if (cc::geometry::screen_2d_kind(records[index]) != first_kind ||
          ((records[index].kind_flags ^ records[0].kind_flags) &
           cc::geometry::kScreen2DStrokeUnclipped) != 0)
        return reject_or_fallback("mixed-primitive-batch");
    }

    validate_producer_view(producer_view_);
    auto viewport = viewport_;
    if (producer_view_.present && producer_view_.canvas_available) {
      viewport = {producer_view_.canvas.x, producer_view_.canvas.y,
                  producer_view_.canvas.width, producer_view_.canvas.height};
    }
    if (viewport[2] <= 0 || viewport[3] <= 0)
      return reject_or_fallback("invalid-viewport");

    const bool hud =
        hud_canvas || state.sharp ||
        (state.depth_always && !authenticated_deferred_world_draw());

    // World TL passes (atmosphere, sky/range replay and temporal ownership) consume
    // TL vertices, not primitive records. Preserve their exact shading and depth
    // contract through the counted reference route until they support expansion.
    if (!hud)
      return reject_or_fallback("world-scene-unsupported");

    ensure_extent();
    if (!scene_.draws.empty() && scene_.hud != hud) {
      flush();
      ensure_extent();
    }
    scene_.hud = hud;

    if (count > screen_2d_capacity_ ||
        scene_.screen_2d_records.size() > screen_2d_capacity_ - count)
      return reject_or_fallback("buffer-full");

    const float vx = float(viewport[0]);
    const float vy = float(viewport[1]);
    const auto scale_x = [&](float x) {
      return (x - vx) * float(scene_.width) / float(viewport[2]);
    };
    const auto scale_y = [&](float y) {
      return (y - vy) * float(scene_.height) / float(viewport[3]);
    };
    const unsigned first_instance = unsigned(scene_.screen_2d_records.size());
    // Bounded geometric growth avoids per-draw heap reallocations while
    // respecting screen_2d_capacity_; recycle_scene retains capacity across frames.
    const std::size_t needed_records = scene_.screen_2d_records.size() + count;
    if (needed_records > scene_.screen_2d_records.capacity()) {
      constexpr std::size_t kInitialScreen2DReserve = 512;
      std::size_t next_capacity =
          std::max(scene_.screen_2d_records.capacity() * 2, kInitialScreen2DReserve);
      if (next_capacity < needed_records)
        next_capacity = needed_records;
      if (next_capacity > screen_2d_capacity_)
        next_capacity = screen_2d_capacity_;
      scene_.screen_2d_records.reserve(next_capacity);
    }
    for (std::size_t index = 0; index < count; ++index) {
      cc::geometry::Screen2DRecord transformed = records[index];
      if (first_kind == cc::geometry::Screen2DKind::rect) {
        transformed.data0[0] = scale_x(transformed.data0[0]);
        transformed.data0[1] = scale_y(transformed.data0[1]);
        transformed.data0[2] = scale_x(transformed.data0[2]);
        transformed.data0[3] = scale_y(transformed.data0[3]);
        if (transformed.data1[1] <= 0.f)
          transformed.data1[1] = 1.f;
      } else if (first_kind == cc::geometry::Screen2DKind::quad) {
        transformed.data0[0] = scale_x(transformed.data0[0]);
        transformed.data0[1] = scale_y(transformed.data0[1]);
        transformed.data0[2] = scale_x(transformed.data0[2]);
        transformed.data0[3] = scale_y(transformed.data0[3]);
        transformed.data1[0] = scale_x(transformed.data1[0]);
        transformed.data1[1] = scale_y(transformed.data1[1]);
        transformed.data1[2] = scale_x(transformed.data1[2]);
        transformed.data1[3] = scale_y(transformed.data1[3]);
      }
      scene_.screen_2d_records.push_back(transformed);
    }

    vk::Draw draw{};
    draw.producer_view = producer_view_;
    draw.main_camera_pass = main_camera_pass_;
    draw.texture = -1;
    draw.sampler = ((state.address_u == 3 ? 3U : 1U) << 4) |
                   ((state.address_v == 3 ? 3U : 1U) << 8) | 3U;
    uint8_t source_factor = 5;
    uint8_t destination_factor = 6;
    if (state.multiply) {
      source_factor = 1;
      destination_factor = 3;
    } else if (state.brighten) {
      source_factor = 9;
      destination_factor = 2;
    } else if (state.subtract) {
      source_factor = vk::kReverseSubtractBlend;
      destination_factor = 2;
    } else if (state.additive) {
      source_factor = 2;
      destination_factor = 2;
    }
    draw.key = {uint8_t(state.blend || state.multiply),
                source_factor,
                destination_factor,
                1,
                uint8_t(state.depth_always ? 8 : 7),
                uint8_t(state.depth_write),
                1,
                0};
    draw.push.target[0] = float(scene_.width);
    draw.push.target[1] = float(scene_.height);
    std::copy(fog_.begin(), fog_.end(), draw.push.fog);
    // Preserve state.fog identically to append_draw: screen_2d.vert carries
    // per-record specular alpha for d3d_scene.frag's vertex-fog mix.
    draw.push.mode[0] = 2u | (state.fog ? 16u : 0u);
    draw.push.mode[1] = 2u;
    draw.push.mode[2] = 2u;

    draw.scissor = producer_scissor(hud);
    // Stroke triangles are clipped and alpha-quantized in logical space by the
    // vertex shader. An additional rounded scissor can discard half-pixel rows.

    draw.screen_2d = true;
    draw.screen_2d_kind = first_kind;
    draw.screen_2d_vertex_count = vertex_count;
    draw.screen_2d_clip = {0.f, float(viewport[2]), 0.f, float(viewport[3])};
    if (clip.active)
      draw.screen_2d_clip = {float(clip.left), float(clip.right),
                             float(clip.top), float(clip.bottom)};
    draw.screen_2d_viewport = {vx, vy, float(viewport[2]), float(viewport[3])};
    draw.first = first_instance;
    draw.count = unsigned(count);

    geometry_statistics_.screen_2d.total_primitives += count;
    switch (family) {
    case cc::geometry::CpuReason::screen_2d_canvas_rectangle:
      geometry_statistics_.screen_2d.canvas_rectangles += count;
      break;
    case cc::geometry::CpuReason::screen_2d_canvas_stroke:
      geometry_statistics_.screen_2d.canvas_strokes += count;
      break;
    case cc::geometry::CpuReason::screen_2d_hud_panel:
      geometry_statistics_.screen_2d.hud_panels += count;
      break;
    case cc::geometry::CpuReason::tint_quad:
      geometry_statistics_.screen_2d.tint_quads += count;
      break;
    default:
      break;
    }

    if (!scene_.order.empty() && !scene_.order.back().clear) {
      auto &previous = scene_.draws.back();
      const bool can_coalesce =
          previous.screen_2d &&
          previous.screen_2d_kind == draw.screen_2d_kind &&
          previous.screen_2d_vertex_count == draw.screen_2d_vertex_count &&
          previous.screen_2d_clip == draw.screen_2d_clip &&
          previous.screen_2d_viewport == draw.screen_2d_viewport &&
          previous.screen_2d_kind != cc::geometry::Screen2DKind::stroke_circle &&
          previous.first + previous.count == draw.first &&
          previous.key.packed() == draw.key.packed() &&
          std::memcmp(&previous.push, &draw.push, sizeof(draw.push)) == 0 &&
          std::memcmp(&previous.scissor, &draw.scissor, sizeof(draw.scissor)) == 0 &&
          ::platform::same_producer_view_bits(previous.producer_view, draw.producer_view);
      if (can_coalesce) {
        previous.count += draw.count;
        observe_producer_draw(previous);
        return cc::geometry::Screen2DSubmission::submitted;
      }
    }

    const std::size_t draw_index = scene_.draws.size();
    scene_.order.push_back({false, unsigned(draw_index)});
    scene_.draws.push_back(std::move(draw));
    observe_producer_draw(scene_.draws.back());
    ++geometry_statistics_.screen_2d.batches;
    return cc::geometry::Screen2DSubmission::submitted;
  }

  void draw(Primitive primitive, const TLVertex *vertices, int count,
            const DrawState &state) override {
    require_producer_live();
    if (mission_targets_unusable_)
      return;
    if (state.blend && state.unsupported_blend)
      throw std::runtime_error(
          "Unsupported MW3 alpha blend factor pair: SRCBLEND=" +
          std::to_string(state.source_blend) + " DESTBLEND=" +
          std::to_string(state.destination_blend));
    if (suppress_model_draws_)
      return;
    // Only the explicitly marked 2D compositor may supply CPU vertices in
    // strict mode. Depth-always also occurs in 3D overlays, so it cannot
    // identify a HUD exemption. Suppressed native draws (replaced in
    // begin_model_draw) are excluded so replaced models are not double-counted.
    if (count > 0 && geometry_mode_ != cc::geometry::Mode::legacy) {
      if (state.sharp) {
        if (state.texture >= 0)
          ++geometry_statistics_.sharp_cpu_canvas_draws;
      } else {
        const auto reason = ::platform::classify_cpu_draw(primitive, state);
        std::uint32_t name_id = state.cpu_diagnostic.name_id;
        // Select the preinterned producer name when a higher-priority classifier
        // overrode a model diagnostic or the scope requested the static sentinel.
        // Preserve kNoNameId (0) for unnamed rejected models when reasons match.
        if (state.cpu_diagnostic.reason != reason ||
            name_id == cc::geometry::CpuCensus::kStaticNameId) {
          name_id = cpu_static_names_[cc::geometry::cpu_reason_index(reason)]
                                      [cpu_primitive_slot(primitive)];
        }
        ++geometry_statistics_.cpu_draw_calls;
        cpu_census_.note_draw(reason, name_id);
        if (geometry_mode_ == cc::geometry::Mode::gpu)
          throw std::runtime_error(cc::geometry::strict_draw_error(
              reason, cpu_census_.name_for(name_id)));
      }
    }
    if (state.texture >= 0 &&
        std::size_t(state.texture) < textures_.size() &&
        deferred_material_binding_ &&
        validated_deferred_binding(textures_[state.texture].surface_key,
                                   state.texture))
      ++deferred_material_admissions_;
    // Ours (#939): a frame of an explosion flipbook sheet, blended over the
    // scene in the sheet's own colours. The UVs say which frame; the shader
    // blends it towards the next frame (d3d_scene.frag), and the vertex
    // colour's alpha fades the whole sprite.
    if (state.effect_sprite.kind == ::platform::EffectSpriteKind::BlastSheet) {
      const std::size_t sheet = state.effect_sprite.sheet;
      if (!wants_modern_blasts() || sheet >= blast_sheet_textures_.size())
        return;
      DrawState frame = state;
      frame.blend = true;
      frame.additive = frame.multiply = frame.brighten = frame.subtract = false;
      frame.unsupported_blend = false;
      frame.depth_write = frame.depth_always = false;
      frame.fog = frame.flat = false;
      frame.texture = blast_sheet_textures_[sheet];
      // Wrapping, so the shader's offset UVs (mech3/blast.cpp, kBlastSheetU)
      // still land on the sheet.
      frame.address_u = frame.address_v = 1;
      // The sheets were lit in daylight when they were rendered. Smoke and
      // dust take the scene's light, so they darken at night like the blast's
      // other smoke; fire sheets keep most of their own colour, since fire
      // makes its own light. The light's colour is mostly taken out: a dusk
      // sun with little blue in it turned the grey smoke olive (c1m1).
      TLVertex lit[5];
      const TLVertex *submitted = vertices;
      if (lighting_.enabled && count > 0 && count <= 5) {
        VisualFloatScope float_scope;
        const auto light = trail_light();
        const bool fire = ::platform::kBlastSheets[sheet].fire;
        constexpr float kFireKeepsOwnColour = 0.65f;
        constexpr float kLightColourKept = 0.3f;
        float level[3];
        for (int c = 0; c < 3; ++c)
          level[c] = std::clamp(light.ambient[c] + mw34::missile_exhaust::kSunWrap * light.sun_color[c],
                                0.0f, 1.0f);
        const float brightness = 0.3f * level[0] + 0.59f * level[1] + 0.11f * level[2];
        for (int c = 0; c < 3; ++c) {
          level[c] = brightness + (level[c] - brightness) * kLightColourKept;
          if (fire) level[c] += (1.0f - level[c]) * kFireKeepsOwnColour;
        }
        for (int i = 0; i < count; ++i)
          lit[i] = vertices[i], lit[i].diffuse = mw34::missile_exhaust::pack_corner(
                                    {level[0], level[1], level[2]}, vertices[i].diffuse);
        submitted = lit;
      }
      append_draw(primitive, submitted, count, frame, false);
      return;
    }
    // Ours (#939): the modern blast's particles are drawn by the shader from
    // their UVs and colours (mech3/blast.cpp). Fire and sparks add light;
    // smoke and dust are blended. Neither writes depth.
    const bool blast_fire = state.effect_sprite.kind == ::platform::EffectSpriteKind::BlastFire;
    const bool blast_smoke = state.effect_sprite.kind == ::platform::EffectSpriteKind::BlastSmoke;
    if (blast_fire || blast_smoke) {
      if (!wants_modern_blasts())
        return;
      DrawState particle = state;
      particle.blend = true;
      particle.additive = blast_fire;
      particle.multiply = particle.brighten = particle.subtract = particle.unsupported_blend = false;
      particle.depth_write = particle.depth_always = false;
      particle.fog = particle.flat = false;
      particle.texture = -1;
      // Smoke takes the scene's light: one level for every puff, from the sun
      // and fill, so it is grey by day and dark at night. The same colour on
      // every puff of a blast matters: the game's transparent queue sorts
      // polygons by depth, overlapping puffs swap order as they pass, and
      // blending gives the same result either way only when their colours
      // match (puffs of different colours flickered; owner, 2026-12-09).
      TLVertex lit[5];
      const TLVertex *submitted = vertices;
      if (blast_smoke && lighting_.enabled && count > 0 && count <= 5) {
        VisualFloatScope float_scope;
        const auto light = trail_light();
        float level[3];
        for (int c = 0; c < 3; ++c)
          level[c] = std::clamp(light.ambient[c] + mw34::missile_exhaust::kSunWrap * light.sun_color[c], 0.0f, 1.0f);
        for (int i = 0; i < count; ++i)
          lit[i] = vertices[i], lit[i].diffuse = mw34::missile_exhaust::pack_corner(
                                    {level[0], level[1], level[2]}, vertices[i].diffuse);
        submitted = lit;
      }
      append_draw(primitive, submitted, count, particle, false);
      return;
    }
    // Ours (#895): missile exhaust flames are drawn by the shader from their
    // UVs, adding light over the scene without writing depth.
    if (state.effect_sprite.kind == ::platform::EffectSpriteKind::MissileExhaust) {
      DrawState flame = state;
      flame.blend = flame.additive = true;
      flame.multiply = flame.brighten = flame.subtract = flame.unsupported_blend = false;
      flame.depth_write = flame.depth_always = false;
      flame.fog = flame.flat = false;
      flame.texture = -1;
      append_draw(primitive, vertices, count, flame, false);
      return;
    }
    // Ours (#997): rain drops and splashes are drawn by the shader from their
    // UVs over the scene, blended and without writing depth, in the colour of
    // the light around them.
    if (state.effect_sprite.kind == ::platform::EffectSpriteKind::Rain) {
      DrawState rain = state;
      rain.blend = true;
      rain.additive = rain.multiply = rain.brighten = rain.subtract = rain.unsupported_blend = false;
      rain.depth_write = rain.depth_always = false;
      rain.fog = rain.flat = false;
      rain.texture = -1;
      // The cockpit glass samples the water field and asks for the scene's
      // colour to be copied just before it.
      // The wet screen pass reflects the scene in wet surfaces and puddles:
      // only in the main view, once the camera is known and something is wet.
      const bool wet_pass = count > 0 && vertices[0].tu >= mw34::world_rain::kWetScreenMarkerU;
      if (wet_pass && (!wet_camera_valid_ || (world_wetness_ <= 0.0f && world_puddles_ <= 0.0f) ||
                       (producer_view_.present &&
                        producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom)))
        return;
      const bool glass = !wet_pass && count > 0 && vertices[0].tu >= mw34::world_rain::kCanopyFieldU;
      if (glass && !bridge_config_.canopy_drops)
        return;
      // The pass lies far behind everything (so the transparent sort draws it
      // first) but covers every pixel: it does its own depth reading.
      if (wet_pass)
        rain.depth_always = true;
      if (wet_pass && vertices[0].tu >= mw34::world_rain::kEffectsReflectionMarkerU) {
        rain.additive = true;  // with blend on: ONE, ONE
      }
      const TLVertex *submitted = vertices;
      TLVertex lit[5];
      // A lightning bolt carries its own light; it is not shaded.
      const bool bolt = count > 0 && vertices[0].tu >= mw34::world_rain::kBoltU && vertices[0].tu < mw34::world_rain::kBoltU + 2.0f;
      if (lighting_.enabled && count <= 5 && !bolt) {
        VisualFloatScope float_scope;
        const auto sun = mw34::sun::uniform({}, display_lighting());
        mw34::world_rain::RainLight light;
        for (int c = 0; c < 3; ++c) {
          light.sun_color[c] = sun.color[c] * sun.direction[3];  // direction.w is the strength
          light.ambient[c] = sun.ambient[c];
        }
        for (int i = 0; i < count; ++i) {
          lit[i] = vertices[i];
          lit[i].diffuse = mw34::world_rain::lit_colour(vertices[i].diffuse, light);
        }
        submitted = lit;
      }
      append_draw(primitive, submitted, count, rain, false);
      if (glass && !scene_.order.empty() && !scene_.order.back().clear) {
        scene_.draws.back().scene_color = true;
        scene_.draws.back().canopy_glass = true;
      }
      if (wet_pass && !scene_.order.empty() && !scene_.order.back().clear) {
        auto &pass = scene_.draws.back();
        // u 200 and up: the effects reflection, drawn last, adding the
        // effects' light to the reflections over a second copy.
        const bool effects = vertices[0].tu >= mw34::world_rain::kEffectsReflectionMarkerU;
        pass.scene_color = !effects;
        pass.effects_color = effects;
        pass.wet_pass = true;
        pass.wet_camera = wet_camera_;
        pass.wet_state = {world_wetness_, world_puddles_,
                          rain_clock_valid_ ? std::fmod(rain_clock_, 600.0f) : 0.0f, 0.0f};
      }
      return;
    }
    // Ours (#895): a missile trail puff is shaded by the sun and its age when
    // the world is sun lit; every other sprite keeps its colours.
    TLVertex shaded[4];
    const TLVertex *submitted = vertices;
    if (state.effect_sprite.kind == ::platform::EffectSpriteKind::MissileTrail &&
        lighting_.enabled && count == 4) {
      // append_draw's own scope starts after this, so shading keeps one too.
      VisualFloatScope float_scope;
      shade_trail_puff(vertices, shaded, state.effect_sprite.life_fraction);
      submitted = shaded;
    }
    // Ours (#939, #1049): observe each sprite once for lighting and/or enhanced
    // explosions, hiding only accepted blast or wreck-fire replacements.
    if (local_lights_observe(submitted, count, state))
      return;
    append_draw(primitive, submitted, count, state,
                state.sharp || (state.depth_always &&
                                !authenticated_deferred_world_draw()));
  }

  void clear_depth_rect(int left, int top, int right, int bottom) override {
    if (mission_targets_unusable_ || right <= left || bottom <= top)
      return;
    const float l = float(left), t = float(top), r = float(right),
                b = float(bottom);
    const TLVertex vertices[] = {{l, t, 0, 1, 0, 0xff000000, 0, 0},
                                 {r, t, 0, 1, 0, 0xff000000, 0, 0},
                                 {r, b, 0, 1, 0, 0xff000000, 0, 0},
                                 {l, b, 0, 1, 0, 0xff000000, 0, 0}};
    DrawState state{};
    state.blend = state.depth_write = state.depth_always = true;
    // Preserve the inherited rasterized depth-only operation and its fractional
    // viewport coverage, without treating it as a color/HUD composition
    // boundary.
    append_draw(Primitive::kFan, vertices, 4, state, scene_.hud, true);
  }

private:
  // Ours (#895): the sun and fill a trail puff is shaded with.
  mw34::missile_exhaust::TrailLight trail_light() const {
    // The lit path's own sun direction, colour and fill (the hemisphere sky
    // when that is on), as uploaded to the GPU (display_lighting: the SDR
    // ambient gain and the Lab preview's lighting), so a trail puff is lit
    // like the world around it.
    const auto sun = mw34::sun::uniform({}, display_lighting());
    mw34::missile_exhaust::TrailLight light;
    for (int c = 0; c < 3; ++c) {
      light.sun_direction[c] = sun.direction[c];
      light.sun_color[c] = sun.color[c] * sun.direction[3];  // direction.w is the strength
      light.ambient[c] = sun.ambient[c];
    }
    light.warm = bridge_config_.effect_lights;
    return light;
  }

  // Ours (#895): each corner of a trail puff gets the colour of the puff's
  // side facing that way. A corner's screen offset from the puff centre is a
  // direction across the camera; the producer camera turns it into the world
  // (columns as in append_draw's capture_tl_view).
  void shade_trail_puff(const TLVertex *in, TLVertex *out, float life_fraction) const {
    zmth::Projection projection{};
    const float *camera = nullptr;
    if (producer_view_.present) {
      std::memcpy(&projection, &producer_view_.projection, sizeof projection);
      camera = producer_view_.camera;
    } else {
      projection = zmth::projection();
      camera = zmth::view().camera.m;
    }
    const auto light = trail_light();
    float centre_x = 0, centre_y = 0;
    for (int i = 0; i < 4; ++i)
      centre_x += in[i].sx * 0.25f, centre_y += in[i].sy * 0.25f;
    for (int i = 0; i < 4; ++i) {
      out[i] = in[i];
      if (!(projection.fx_near > 0) || !(projection.fy_near > 0))
        continue;
      const float across = (in[i].sx - centre_x) / projection.fx_near;
      const float down = (in[i].sy - centre_y) / projection.fy_near;
      float direction[3];
      for (int axis = 0; axis < 3; ++axis)
        direction[axis] = camera[axis] * across + camera[3 + axis] * down;
      const float length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] +
                                     direction[2] * direction[2]);
      const float lit = length > 0 ? (direction[0] * light.sun_direction[0] +
                                      direction[1] * light.sun_direction[1] +
                                      direction[2] * light.sun_direction[2]) / length
                                   : 0.0f;
      out[i].diffuse = mw34::missile_exhaust::pack_corner(
          mw34::missile_exhaust::trail_corner_colour(lit, life_fraction, light), in[i].diffuse);
    }
  }

  template <typename Step>
  void submit_renderer_step(Step step) {
    if (worker_)
      worker_->post(std::move(step));
    else
      step();
  }

  void begin_scene_housekeeping() {
    prepared_.reset_poses();
    if (!scene_.draws.empty())
      flush();
    // The scene is empty here, so releasing skin slots cannot split a draw.
    retire_skin_textures();
    complete_local_light_packets();
    terrain_albedo_.discard_sample();
    hemisphere_scene_submitted_ = false;
    ensure_extent();
    // Cleanup once per scene instead of scanning the preloaded cache per draw.
    prune_native_geometry_slice();
    const bool hdr_enabled = sdlfe::lighting_uses_hdr(window_, display_mode_);
    if (hdr_enabled != display_hdr_) {
      drain();
      display_hdr_ = hdr_enabled;
      renderer_->update_lighting_settings(display_lighting());
    }
  }

  void require_producer_live() const {
    if (producer_failed_ || producer_generation_exhausted_)
      throw std::runtime_error("Core producer requires explicit reset after abandonment");
  }
  static void validate_producer_view(const ::platform::ProducerView& view) {
    const bool original = view.purpose == ::platform::ProducerPurpose::Original;
    const bool known = original || view.purpose == ::platform::ProducerPurpose::MainWorld ||
                       view.purpose == ::platform::ProducerPurpose::WorldZoom;
    if (view.record_version != ::platform::kProducerViewRecordVersion || !known ||
        view.present == original ||
        (view.present && (!view.producer_generation || !view.mission_epoch)) ||
        (!view.present && (view.producer_generation || view.mission_epoch)))
      throw std::runtime_error("Invalid Core producer view provenance");
    // No numeric policy: original NaNs and stale inverses are owned data.
  }
  VkRect2D producer_scissor(bool hud = false) const {
    const VkRect2D full_scene{{0, 0}, {scene_.width, scene_.height}};
    if (hud || !producer_view_.present ||
        producer_view_.purpose != ::platform::ProducerPurpose::WorldZoom ||
        !producer_view_.camera_rect_available)
      return full_scene;

    auto viewport = viewport_;
    if (producer_view_.canvas_available)
      viewport = {producer_view_.canvas.x, producer_view_.canvas.y,
                  producer_view_.canvas.width, producer_view_.canvas.height};
    if (viewport[2] <= 0 || viewport[3] <= 0 ||
        producer_view_.camera_rect.width <= 0 ||
        producer_view_.camera_rect.height <= 0 ||
        scene_.width > std::uint32_t(std::numeric_limits<std::int32_t>::max()) ||
        scene_.height > std::uint32_t(std::numeric_limits<std::int32_t>::max())) {
      static std::atomic_flag invalid_world_zoom_scissor_logged = ATOMIC_FLAG_INIT;
      if (!invalid_world_zoom_scissor_logged.test_and_set())
        MW3_LOG(W,
                     "Core renderer: invalid WorldZoom scissor inputs; "
                     "using full scene (logged once)\n");
      return full_scene;
    }

    // Match canvas_to_render: transform both edges with integer truncation,
    // then derive the size. Mapping a size alone can grow fractional edges.
    const auto map_edge = [](std::int64_t coordinate, std::int32_t origin,
                             std::uint32_t scene_extent,
                             std::int32_t viewport_extent) {
      return (coordinate - origin) * std::int64_t(scene_extent) /
             viewport_extent;
    };
    const auto clamp_edge = [](std::int64_t edge, std::uint32_t extent) {
      return std::clamp<std::int64_t>(edge, 0, extent);
    };
    const auto& rect = producer_view_.camera_rect;
    const auto left = clamp_edge(
        map_edge(rect.x, viewport[0], scene_.width, viewport[2]), scene_.width);
    const auto top = clamp_edge(
        map_edge(rect.y, viewport[1], scene_.height, viewport[3]), scene_.height);
    const auto right = clamp_edge(
        map_edge(std::int64_t(rect.x) + rect.width, viewport[0], scene_.width,
                 viewport[2]), scene_.width);
    const auto bottom = clamp_edge(
        map_edge(std::int64_t(rect.y) + rect.height, viewport[1], scene_.height,
                 viewport[3]), scene_.height);
    return {{std::int32_t(left), std::int32_t(top)},
            {std::uint32_t(right - left), std::uint32_t(bottom - top)}};
  }
  void discard_gameplay_frame() noexcept {
    if (!std::exchange(gameplay_frame_, false))
      return;
    if (worker_) {
      try {
        worker_->drain();
      } catch (...) {
        // A failed worker has stopped executing jobs. It retains the error
        // for the next submission or wait.
      }
    }
    renderer_->reset_gameplay_world();
  }
  void clear_producer_work(bool failed) noexcept {
    temporal_frame_since_present_ = false;
    try { reset_drawn_camera_history(); } catch (...) {}
    const auto previous_view = producer_view_;
    scene_ = {};
    pending_local_packets_.clear();
    pending_local_bytes_ = 0;
    terrain_albedo_.discard_sample();
    hemisphere_scene_submitted_ = false;
    // A mission change clears the work more than once before the next mission
    // asks which textures are still there, so the receipts add up until then,
    // keeping the newest of each texture. merge() and swap() allocate nothing: this
    // function must not throw.
    submitted_textures_.merge(cleared_receipts_);
    cleared_receipts_.clear();
    cleared_receipts_.swap(submitted_textures_);
    receipts_to_restore_.clear();
    invalidate_scene_bindings();
    deferred_material_binding_.reset();
    native_context_ = {};
    suppress_model_draws_ = false;
    local_active_ = false;
    producer_view_ = {};
    main_camera_pass_ = false;
    discard_gameplay_frame();
    reset_lens_flare_history();
    resident_width_ = resident_height_ = 0;
    resident_mission_targets_ = false;
    resident_frontend_ = false;
    failed_resize_extent_ = {};
    if (producer_reset_generation_ == std::numeric_limits<std::uint64_t>::max())
      producer_generation_exhausted_ = true;
    else
      ++producer_reset_generation_;
    producer_failed_ = failed || producer_generation_exhausted_;
    if (producer_observer_) {
      testing::ProducerViewObservation observation{};
      observation.stage = failed ? testing::ProducerViewStage::abandon : testing::ProducerViewStage::reset;
      observation.failed = producer_failed_;
      observation.view = previous_view;
      observation.scene_draws = scene_.draws.size();
      observation.pending_local_packets = pending_local_packets_.size();
      observation.upload_receipts = submitted_textures_.size();
      producer_observer_->backend(observation);
    }
  }
  static testing::ProducerViewObservation producer_draw_observation(
      const vk::Draw& draw, const vk::Scene& scene, std::uint64_t packet) {
    testing::ProducerViewObservation observation{};
    observation.view = draw.producer_view;
    observation.packet = packet;
    observation.first = draw.first;
    observation.count = draw.count;
    observation.scissor_offset = {draw.scissor.offset.x, draw.scissor.offset.y};
    observation.scissor_extent = {draw.scissor.extent.width,
                                  draw.scissor.extent.height};
    observation.sun_tl = bool(draw.sun_tl);
    observation.height_binding = bool(draw.height_binding);
    observation.prepared_model = draw.prepared_model;
    observation.surface_eye = draw.surface_eye;
    observation.producer = std::uint8_t(draw.producer);
    observation.key_instance = draw.stable_key.instance;
    observation.key_generation = draw.stable_key.generation;
    observation.key_batch = draw.stable_key.batch;
    observation.key_valid = draw.stable_key.valid;
    observation.blended = draw.key.blend != 0;
    observation.depth_write = draw.key.zwrite != 0;
    std::copy(std::begin(draw.push.mode), std::end(draw.push.mode), observation.mode.begin());
    observation.instance_color = draw.model ? draw.model->color : 0;
    observation.sampler = draw.sampler;
    if (draw.sun_tl) {
      observation.camera_world = draw.sun_tl->camera_world;
      observation.projection = draw.sun_tl->projection;
    }
    const auto offset = std::size_t(draw.first) * sizeof(TLVertex);
    if (draw.count && offset <= scene.vertices.size() &&
        scene.vertices.size() - offset >= sizeof(TLVertex))
      std::memcpy(&observation.first_vertex, scene.vertices.data() + offset, sizeof(TLVertex));
    return observation;
  }
  void observe_producer_draw(const vk::Draw& draw) {
    if (!producer_observer_) return;
    auto observation = producer_draw_observation(draw, scene_, 0);
    observation.stage = testing::ProducerViewStage::append;
    observation.scene_draws = scene_.draws.size();
    observation.pending_local_packets = pending_local_packets_.size();
    // An HD cockpit's rows wait until its emission succeeds (prepared_gpu_adapter.inc).
    if (deferred_producer_observations_) {
      deferred_producer_observations_->push_back(observation);
      return;
    }
    producer_observer_->producer(observation);
  }
  void observe_producer_packet(const vk::Scene& scene, std::uint64_t packet, bool local) {
    if (!producer_observer_) return;
    for (const auto& draw : scene.draws) {
      auto observation = producer_draw_observation(draw, scene, packet);
      observation.stage = local ? testing::ProducerViewStage::local_packet : testing::ProducerViewStage::packet;
      observation.scene_draws = scene.draws.size();
      observation.pending_local_packets = pending_local_packets_.size();
      producer_observer_->producer(observation);
    }
  }
  void observe_worker_packet(const vk::Scene& scene, std::uint64_t packet) noexcept {
    if (!producer_observer_) return;
    for (const auto& draw : scene.draws) {
      auto observation = producer_draw_observation(draw, scene, packet);
      observation.stage = testing::ProducerViewStage::packet;
      producer_observer_->backend(observation);
    }
  }

  int32_t prepared_normal(const ::platform::prepared::NormalImage &image,
      const std::shared_ptr<const ::platform::prepared::Textures> &owner = {}) {
    auto found = prepared_normals_.find(&image);
    const auto prior_owner = prepared_skin_normal_owners_.find(&image);
    // Cache eviction can reuse an image address before the current scene ends. An expired
    // skin owner means the cached slot holds an evicted skin's pixels, so it is retired even
    // when the caller is a model normal (null owner); comparing two null owners would
    // otherwise treat the stale slot as a match.
    const auto prior_skin = prior_owner == prepared_skin_normal_owners_.end()
                                ? nullptr
                                : prior_owner->second.lock();
    const bool stale_skin_slot = found != prepared_normals_.end() &&
                                 prior_owner != prepared_skin_normal_owners_.end() &&
                                 (!prior_skin || prior_skin != owner);
    if (stale_skin_slot) {
      retiring_skin_textures_.push_back(found->second);
      prepared_normals_.erase(found);
      prepared_skin_normal_owners_.erase(prior_owner);
      found = prepared_normals_.end();
    }
    if (found != prepared_normals_.end())
      return found->second;
    int32_t handle;
    if (owner) {
      // As in prepared_texture: a skin's normal map can be evicted under this slot.
      handle = create_sourced_texture(int(image.width), int(image.height),
                                      reinterpret_cast<const uint8_t *>(image.pixels.data()),
                                      vk::TextureSource::normal);
    } else {
      handle = create_model_texture(image.width, image.height, vk::TextureSource::normal,
                                    [&](Texture &entry) { entry.prepared_normal = &image; });
    }
    prepared_normals_.emplace(&image, handle);
    if (owner) prepared_skin_normal_owners_.emplace(&image, owner);
    return handle;
  }

  bool temporal_dump_diagnostics_enabled() const noexcept {
    return bridge_config_.temporal_inputs && !bridge_config_.temporal_dump_frames.empty();
  }

  // The producer is synchronous. Packets retain this copied label, never the
  // borrowed native node or source-asset string.
  static std::array<char, 32> temporal_diag_asset(const void *source_node) noexcept {
    const auto *node = static_cast<const zcls::Node *>(source_node);
    return mw34::temporal::copy_temporal_diag_name(
        node && node->source_asset ? node->source_asset->name.c_str() : nullptr);
  }

  static mw34::temporal::TemporalKeyReason map_temporal_reject_reason(
      ::platform::ModelDrawContext::TemporalRejectReason reason) noexcept {
    using Src = ::platform::ModelDrawContext::TemporalRejectReason;
    using Dst = mw34::temporal::TemporalKeyReason;
    switch (reason) {
    case Src::None:
    case Src::NoLifetime:
    case Src::Sky:
      return Dst::no_lifetime;
    case Src::Blended:
      return Dst::blended;
    case Src::Morphing:
      return Dst::morphing;
    case Src::Overlay:
      return Dst::overlay;
    case Src::Cycling:
      return Dst::cycling;
    case Src::Height:
      return Dst::height;
    case Src::WrongView:
      return Dst::wrong_view;
    }
    return Dst::no_lifetime;
  }

  void record_temporal_draw_diag(vk::Draw &draw,
                                 const mw34::temporal::TemporalDrawDiag &diag) {
    if (temporal_dump_diagnostics_enabled())
      draw.temporal_diag = std::make_shared<mw34::temporal::TemporalDrawDiag>(diag);
  }

  void append_draw(Primitive primitive, const TLVertex *vertices, int count,
                   const DrawState &state, bool hud, bool depth_only = false) {
    VisualFloatScope float_scope;
    require_producer_live();
    validate_producer_view(producer_view_);
    zmth::Projection projection{};
    const float* camera = nullptr;
    auto viewport = viewport_;
    if (producer_view_.present) {
      static_assert(sizeof(projection) == sizeof(producer_view_.projection), "projection storage");
      std::memcpy(&projection, &producer_view_.projection, sizeof projection);
      camera = producer_view_.camera;
      if (producer_view_.canvas_available)
        viewport = {producer_view_.canvas.x, producer_view_.canvas.y,
                    producer_view_.canvas.width, producer_view_.canvas.height};
    } else {
      projection = zmth::projection();
      camera = zmth::view().camera.m;
    }
    CpuInterval interval(cpu_profile_ ? &append_ticks_ : nullptr);
    if (count <= 0) {
      return;
    }
    ensure_extent();
    if (!scene_.draws.empty() && scene_.hud != hud) {
      flush();
      ensure_extent();
    }
    scene_.hud = hud;
    const unsigned first = unsigned(scene_.vertices.size() / sizeof(TLVertex));
    const auto add = [&](TLVertex vertex) {
      vertex.sx =
          (vertex.sx - viewport[0]) * scene_.width / float(viewport[2]);
      vertex.sy =
          (vertex.sy - viewport[1]) * scene_.height / float(viewport[3]);
      if (vertex.rhw <= 0) {
        vertex.rhw = 1;
      }
      const auto *bytes = reinterpret_cast<const unsigned char *>(&vertex);
      scene_.vertices.insert(scene_.vertices.end(), bytes,
                             bytes + sizeof(TLVertex));
    };
    if (primitive == Primitive::kFan) {
      for (int i = 1; i + 1 < count; ++i) {
        add(vertices[0]);
        add(vertices[i]);
        add(vertices[i + 1]);
      }
    } else if (primitive == Primitive::kStrip) {
      for (int i = 0; i + 2 < count; ++i) {
        add(vertices[i + (i & 1)]);
        add(vertices[i + 1 - (i & 1)]);
        add(vertices[i + 2]);
      }
    } else if (primitive == Primitive::kPoints) {
      for (int i = 0; i < count; ++i) {
        TLVertex a = vertices[i], b = a, c = a, d = a;
        b.sx += 1;
        c.sy += 1;
        d.sx += 1;
        d.sy += 1;
        add(a);
        add(b);
        add(c);
        add(b);
        add(d);
        add(c);
      }
    } else {
      throw std::runtime_error("Unsupported mw3-re draw primitive");
    }
    const unsigned drawn =
        unsigned(scene_.vertices.size() / sizeof(TLVertex)) - first;
    if (!drawn) {
      return;
    }
    if (state.wireframe) {
      throw std::runtime_error(
          "Wireframe is unavailable in the Vulkan Training trial");
    }

    vk::Draw draw{};
    draw.producer_view = producer_view_;
    draw.main_camera_pass = main_camera_pass_;
    draw.native_sky = state.native_sky;
    draw.depth_only = depth_only;
    draw.first = first;
    draw.count = drawn;
    draw.texture =
        state.texture < 0 ? -1 : int(bind_texture(state.texture, state.sharp));
    // Built from this draw's owned producer view (projection/camera/viewport above), never
    // from the live global camera, so queued draws keep the view they were recorded with.
    auto capture_tl_view = [&]() {
      auto tl = std::make_shared<mw34::sun::Tl>();
      const auto &proj = projection;
      if (proj.near_z > 0 && proj.fx_near > 0 && proj.fy_near > 0 &&
          viewport[2] > 0 && viewport[3] > 0) {
        tl->projection = {
            proj.near_z,
            proj.fx_near * float(scene_.width) / float(viewport[2]),
            proj.fy_near * float(scene_.height) / float(viewport[3]),
            (proj.cx - float(viewport[0])) * float(scene_.width) /
                float(viewport[2]),
            (proj.cy - float(viewport[1])) * float(scene_.height) /
                float(viewport[3]),
            proj.far_z > 0 ? proj.far_z : 1000.0f};
        const float *m = camera;
        tl->camera_world = {m[0], m[3],  m[6], m[9], m[1], m[4],
                            m[7], m[10], m[2], m[5], m[8], m[11]};
      } else {
        tl->projection = {1.0f,
                          float(scene_.width),
                          float(scene_.height),
                          float(scene_.width) * .5f,
                          float(scene_.height) * .5f,
                          1000.0f};
        tl->camera_world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
      }
      return tl;
    };
    // Native sky keeps its unlit TL material role. The owned view is only
    // for intentional campaign/profile sky shading in apply_atmosphere.
    if (lighting_.enabled && state.native_sky)
      draw.sky_view = capture_tl_view();
    // Fixed-function translucent effects and multiply passes retain their
    // original unlit output. Applying the world sun equation to their texture
    // and vertex colour turns emissive beams and flashes into dark shadows.
    if (lighting_.enabled && !state.native_sky && state.texture >= 0) {
      const auto &tex_entry = textures_.at(state.texture);
      const auto key = tex_entry.surface_key;
      const auto epoch = tex_entry.group_load_epoch;
      const auto texture_version = tex_entry.version;
      const auto tex_name = tex_entry.name;
      if (epoch == group_load_epoch_ && key.hash != 0) {
        const bool apply_sun_lighting = !state.blend && !state.multiply;
        int norm_idx = lighting_.normals && apply_sun_lighting
                           ? deferred_surface_normal_index(key, state.texture)
                           : -1;
        if (norm_idx >= 0) {
          const bool first_normal_handle =
              surface_normal_textures_.find(norm_idx) ==
              surface_normal_textures_.end();
          int norm_handle = surface_normal_texture(norm_idx);
          mw34::timing::ScopedDuration upload_timer(
              first_normal_handle
                  ? producer_resource_timing_.page_upload_target()
                  : nullptr);
          draw.normal_texture = int(bind_texture(norm_handle, false));
        } else {
          draw.normal_texture = -1;
        }
        if (apply_sun_lighting)
          draw.sun_tl = capture_tl_view();
        if (measuring_terrain_albedo() && apply_sun_lighting && !hud && !depth_only &&
            primitive != Primitive::kPoints && projection.near_z > 0 &&
            projection.fx_near > 0 && projection.fy_near > 0 &&
            viewport[2] > 0 && viewport[3] > 0) {
          // Same gate as capture_tl_view(): otherwise camera_world is its
          // identity fallback and the positions would not be world space.
          // Original TL positions precede viewport scaling. Reversed depth,
          // not texture RHW, inverts the same projection as sun_tl.vert.
          // Only three positions live on the stack; no vertex buffer is copied.
          const auto world_position = [&](const TLVertex &vertex) {
            const std::array<double, 3> camera_position{
                (double(vertex.sx) - projection.cx) /
                    (double(projection.fx_near) * vertex.sz),
                (double(vertex.sy) - projection.cy) /
                    (double(projection.fy_near) * vertex.sz),
                double(projection.near_z) / vertex.sz};
            std::array<float, 3> world{};
            const auto &camera_world = draw.sun_tl->camera_world;
            for (unsigned axis = 0; axis < 3; ++axis)
              world[axis] = float(camera_world[axis * 4] * camera_position[0] +
                  camera_world[axis * 4 + 1] * camera_position[1] +
                  camera_world[axis * 4 + 2] * camera_position[2] +
                  camera_world[axis * 4 + 3]);
            return world;
          };
          const auto measure_triangle = [&](int first, int second, int third) {
            if (!(vertices[first].sz > 0) || !(vertices[second].sz > 0) ||
                !(vertices[third].sz > 0))
              return;
            // Native backface() uses (v0-v1) x (v2-v1). Reverse its
            // clockwise order for the helper's right-handed edge cross.
            terrain_albedo_.add_triangle(state.texture, texture_version,
                world_position(vertices[first]), world_position(vertices[third]),
                world_position(vertices[second]));
          };
          if (primitive == Primitive::kFan) {
            for (int index = 1; index + 1 < count; ++index)
              measure_triangle(0, index, index + 1);
          } else if (primitive == Primitive::kStrip) {
            for (int index = 0; index + 2 < count; ++index) {
              const auto triangle = mw34::sun::native_strip_triangle(index, count);
              measure_triangle(triangle[0], triangle[1], triangle[2]);
            }
          }
        }
        const auto &proj = projection;
        if (lighting_.normals && apply_sun_lighting) {
          draw.surface_parameters =
              deferred_surface_parameters(key, state.texture);
          if (draw.surface_parameters[3] > .5f && proj.near_z > 0 &&
              proj.fx_near > 0 && proj.fy_near > 0 && viewport[2] > 0 &&
              viewport[3] > 0) {
            const auto &eye = draw.sun_tl->camera_world;
            draw.surface_eye = {eye[3], eye[7], eye[11], 1.f};
          }
        }
        if (apply_sun_lighting) {
          auto norms = std::make_shared<std::vector<std::array<float, 3>>>(
              drawn, std::array<float, 3>{0, 0, 0});
          draw.lit_normals = std::move(norms);
        }
        if (norm_idx >= 0 && !logged_first_normal_trace_) {
          logged_first_normal_trace_ = true;
          MW3_LOG(
              I,
              "[SURFACE_NORMAL_TRACE] First authenticated surface "
              "normal bound: "
              "name=%s key={w=%u, h=%u, fmt=%u, hash=0x%llx} slot=%d "
              "normal_slot=%d normal_index=%d catalog=%s "
              "uv_transform=[1,0,0,0,1,0] sampler_address=[%d,%d] "
              "proj=[near=%f, fx_near=%f, fy_near=%f, cx=%f, cy=%f] "
              "viewport=[%d,%d,%d,%d] scene=[%u,%u] v0=[sx=%f, sy=%f, "
              "sz=%f, rhw=%f, u=%f, v=%f]\n",
              tex_name.c_str(), key.width, key.height, key.format,
              (unsigned long long)key.hash, draw.texture, draw.normal_texture,
              norm_idx,
              surface_normals_.cache.authored.count(key) ? "authored" : "world",
              state.address_u, state.address_v, proj.near_z, proj.fx_near,
              proj.fy_near, proj.cx, proj.cy, viewport[0], viewport[1],
              viewport[2], viewport[3], scene_.width, scene_.height,
              vertices[0].sx, vertices[0].sy, vertices[0].sz, vertices[0].rhw,
              vertices[0].tu, vertices[0].tv);
        }
      }
    }
    if (state.texture >= 0 &&
        (bridge_config_.water_detail || bridge_config_.cloud_detail)) {
      // draw is value-initialized per submission, so no earlier draw can leak
      // a detail role/image; a miss preserves this draw's ordinary normal map.
      surface_normals_load();
      const auto &key = textures_.at(std::size_t(state.texture)).surface_key;
      if (const auto *binding = mw34::detail::find_binding(
              surface_normals_.detail_bindings, key, scene_.detail_settings)) {
        draw.detail_role = binding->role;
        if (binding->normal_index < 0)
          throw std::runtime_error(
              "Validated surface detail role lost its normal image");
        const bool first_normal_handle =
            surface_normal_textures_.find(binding->normal_index) ==
            surface_normal_textures_.end();
        const int32_t normal_handle =
            surface_normal_texture(binding->normal_index);
        mw34::timing::ScopedDuration upload_timer(
            first_normal_handle
                ? producer_resource_timing_.page_upload_target()
                : nullptr);
        draw.normal_texture = int(bind_texture(normal_handle, false));
      }
    }
    const bool sharp = state.sharp && state.filter == ::platform::TextureFilter::kDefault &&
                       state.texture >= 0 &&
                       !textures_.at(state.texture).held_copy;
    draw.sampler = (state.address_u == 3 ? 3U : 1U) << 4 |
                   (state.address_v == 3 ? 3U : 1U) << 8 |
                   (state.filter == ::platform::TextureFilter::kNearest ? 0U :
                    state.filter == ::platform::TextureFilter::kLinear ? 3U :
                    state.sharp && !sharp ? 0U : 3U);
    if (!hud)
      draw.sampler |= 0x10000U;
    // D3DBLEND factors; 14 is ours: ONE, ONE through a reverse subtract (vk_scene's pipeline).
    uint8_t source_factor = 5, destination_factor = 6;
    if (state.multiply)
      source_factor = 1, destination_factor = 3;
    else if (state.brighten)
      source_factor = 9, destination_factor = 2;
    else if (state.subtract)
      source_factor = vk::kReverseSubtractBlend, destination_factor = 2;
    else if (state.additive)
      source_factor = 2, destination_factor = 2;
    draw.key = {uint8_t(state.blend || state.multiply),
                source_factor,
                destination_factor,
                1,
                uint8_t(state.depth_always ? 8 : 7),
                uint8_t(state.depth_write),
                1,
                0};
    // Final draw policy is known here. Ineligible passes never ask for new
    // height provenance, including deferred packets captured in model scope.
    if (lighting_.enabled && lighting_.normals && state.texture >= 0 &&
        native_ground_draw_eligible(state, hud, depth_only, geometry_debug_,
                                    primitive == Primitive::kPoints)) {
      const auto &slot = textures_.at(state.texture);
      draw.height_binding = deferred_height_binding(slot.surface_key, state.texture);
      if (draw.height_binding) {
        // projection is selected from the producing view above.
        if (!(projection.near_z > 0) || !(projection.fx_near > 0) ||
            !(projection.fy_near > 0) || !(projection.far_z > projection.near_z) ||
            !std::isfinite(projection.near_z) || !std::isfinite(projection.fx_near) ||
            !std::isfinite(projection.fy_near) || !std::isfinite(projection.far_z) ||
            !std::isfinite(projection.cx) || !std::isfinite(projection.cy) ||
            viewport[2] <= 0 || viewport[3] <= 0)
          throw std::runtime_error("POM native ground requires a valid native projection");
        const float *m = camera;
        const ::platform::prepared::Matrix camera_to_world{
            m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10],
            m[2], m[5], m[8], m[11], 0, 0, 0, 1};
        draw.surface_eye = native_height_eye(camera_to_world);
      }
    }
    draw.push.target[0] = float(scene_.width);
    draw.push.target[1] = float(scene_.height);
    std::copy(fog_.begin(), fog_.end(), draw.push.fog);
    draw.push.mode[0] = 2 | (draw.texture >= 0 ? 4 : 0) | (state.fog ? 16 : 0);
    if (sharp)
      draw.push.mode[0] |= 64;
    std::string_view texture_name{};
    unsigned catalog_kind = 0U;
    float catalog_radius = 0.0f;
    // Effect sprites fade where they meet a surface (#892); vk_scene copies the
    // depth they need and drops the flag where it cannot.
    if (state.texture >= 0) {
      const auto &slot = textures_.at(std::size_t(state.texture));
      texture_name = slot.name;
      const auto catalog_entry = local_catalog_.find(slot.surface_key);
      if (catalog_entry != local_catalog_.end()) {
        catalog_kind = catalog_entry->second.kind;
        catalog_radius = catalog_entry->second.radius;
      }
      const mw34::soft_edges::SpriteDraw sprite{
          hud,         sharp,          state.blend,    state.depth_write,
          state.additive, state.multiply, state.brighten, state.subtract,
          slot.name,   catalog_kind};
      draw.push.mode[0] |= mw34::soft_edges::flags_for(sprite);
    }
    const mw34::world_rain::EffectsReflectionSprite reflection_sprite{
        hud,
        sharp,
        depth_only,
        state.blend,
        state.depth_write,
        state.multiply,
        state.brighten,
        state.subtract,
        state.effect_sprite,
        vertices[0].tu,
        texture_name,
        catalog_kind,
        catalog_radius};
    draw.effects_reflection_source =
        mw34::world_rain::effects_reflection_source(reflection_sprite);
    // The modern blast's particles (#939) share the exhaust's procedural
    // branch (their u is 4 and above) and fade where they meet a surface.
    const auto effect_kind = state.effect_sprite.kind;
    const bool blast_particle = effect_kind == ::platform::EffectSpriteKind::BlastFire ||
                                effect_kind == ::platform::EffectSpriteKind::BlastSmoke ||
                                effect_kind == ::platform::EffectSpriteKind::BlastSheet;
    if (effect_kind == ::platform::EffectSpriteKind::MissileExhaust || blast_particle)
      draw.push.mode[0] |= mw34::missile_exhaust::kExhaustFlag;
    if (blast_particle) {
      draw.push.mode[0] |= mw34::soft_edges::kSoftEdgeFlag;
      if (effect_kind == ::platform::EffectSpriteKind::BlastFire)
        draw.push.mode[0] |= mw34::soft_edges::kSoftEdgeAdditiveFlag;
    }
    // Rain fades into the surfaces behind it, and a splash reads the scene
    // depth to show only where it lands (vk_scene copies the depth).
    if (state.effect_sprite.kind == ::platform::EffectSpriteKind::Rain)
      draw.push.mode[0] |= mw34::world_rain::kRainFlag | mw34::soft_edges::kSoftEdgeFlag;
    constexpr unsigned texture = 2U << 8;
    constexpr unsigned diffuse = 0;
    draw.push.mode[1] = draw.texture < 0     ? 2 | diffuse
                        : state.color_select ? 2 | texture
                                             : 4 | texture;
    draw.push.mode[2] = draw.texture < 0
                            ? 2 | diffuse
                            : (state.alpha_modulate ? 4 : 2) | texture;
    draw.scissor = producer_scissor(hud);
    draw.static_scenery =
        bridge_config_.temporal_inputs && state.static_scenery && !hud && !depth_only &&
        !state.native_sky && !state.sharp && !state.blend && !state.multiply &&
        !state.additive && !state.brighten && !state.subtract && !state.depth_always &&
        state.depth_write && !state.alpha_modulate && !draw.height_binding && !draw.detail_role &&
        !(draw.push.mode[0] & 32U) &&
        state.effect_sprite.kind == ::platform::EffectSpriteKind::None &&
        producer_view_.present &&
        (producer_view_.purpose == ::platform::ProducerPurpose::MainWorld ||
         producer_view_.purpose == ::platform::ProducerPurpose::WorldZoom);
    if (native_ground_draw_eligible(state, hud, depth_only, geometry_debug_,
                                    primitive == Primitive::kPoints)) {
      apply_fixture_observation(draw, deferred_fixture_observation(state.texture));
      const bool usable_tl_view =
          draw.sun_tl && projection.near_z > 0 && projection.fx_near > 0 &&
          projection.fy_near > 0 && viewport[2] > 0 && viewport[3] > 0 &&
          std::isfinite(projection.near_z) && std::isfinite(projection.fx_near) &&
          std::isfinite(projection.fy_near) && std::isfinite(projection.cx) &&
          std::isfinite(projection.cy) &&
          std::all_of(draw.sun_tl->camera_world.begin(),
                      draw.sun_tl->camera_world.end(),
                      [](float value) { return std::isfinite(value); });
      if (usable_tl_view && state.texture >= 0)
        apply_headlight_lens_payload(draw, deferred_headlight_lens_payload(state.texture));
    }
    if (!scene_.order.empty() && !scene_.order.back().clear) {
      auto &previous = scene_.draws.back();
      if (!previous.model && !previous.native_alpha && !previous.screen_2d &&
          previous.depth_only == draw.depth_only && previous.native_sky == draw.native_sky &&
          ::platform::same_producer_view_bits(previous.producer_view, draw.producer_view) &&
          previous.texture == draw.texture && previous.normal_texture == draw.normal_texture &&
          bool(previous.sun_tl) == bool(draw.sun_tl) &&
          (!draw.sun_tl || (previous.sun_tl->camera_world == draw.sun_tl->camera_world &&
                            previous.sun_tl->projection == draw.sun_tl->projection)) &&
          bool(previous.sky_view) == bool(draw.sky_view) &&
          (!draw.sky_view || (previous.sky_view->camera_world == draw.sky_view->camera_world &&
                              previous.sky_view->projection == draw.sky_view->projection)) &&
          bool(previous.lit_normals) == bool(draw.lit_normals) &&
          bool(previous.raw_fog) == bool(draw.raw_fog) &&
          previous.surface_parameters == draw.surface_parameters &&
          previous.surface_eye == draw.surface_eye &&
          previous.emission_index == draw.emission_index &&
          mw34::materials::same_height_binding(previous.height_binding, draw.height_binding) &&
          previous.sampler == draw.sampler && previous.prepared_model == draw.prepared_model &&
          previous.producer == draw.producer && previous.stable_key == draw.stable_key &&
          previous.key.packed() == draw.key.packed() && !previous.wet_pass &&
          !previous.canopy_glass && !draw.canopy_glass &&
          (!bridge_config_.temporal_inputs || previous.static_scenery == draw.static_scenery) &&
          previous.effects_reflection_source == draw.effects_reflection_source &&
          std::memcmp(&previous.push, &draw.push, sizeof(draw.push)) == 0) {
          if (previous.lit_normals && draw.lit_normals) {
              auto merged_normals =
                  std::make_shared<std::vector<std::array<float, 3>>>(*previous.lit_normals);
              merged_normals->insert(merged_normals->end(), draw.lit_normals->begin(),
                                     draw.lit_normals->end());
              previous.lit_normals = std::move(merged_normals);
          }
          // Raw fog is attached only to CPU-clipped prepared draws, which are pushed directly and
          // never built here, so today this branch cannot see two raw-fog draws. Merge it exactly
          // like the normals anyway: a merged draw whose raw_fog stayed short would throw
          // "Clipped raw-fog range mismatch" at submit.
          if (previous.raw_fog && draw.raw_fog) {
              auto merged_fog =
                  std::make_shared<std::vector<std::array<float, 4>>>(*previous.raw_fog);
              merged_fog->insert(merged_fog->end(), draw.raw_fog->begin(), draw.raw_fog->end());
              previous.raw_fog = std::move(merged_fog);
          }
          previous.count += drawn;
          if (temporal_dump_diagnostics_enabled() && previous.temporal_diag)
              ++previous.temporal_diag->logical_draws;
          observe_producer_draw(previous);
          return;
      }
    }
    const std::size_t draw_index = scene_.draws.size();
    if (temporal_dump_diagnostics_enabled()) {
      mw34::temporal::TemporalDrawDiag diag{};
      diag.path = mw34::temporal::TemporalDrawPath::cpu_tl;
      diag.has_producer_reason = true;
      if (draw.static_scenery) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::static_scenery;
      } else if (draw.height_binding) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::height;
      } else if (draw.detail_role) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::cycling;
      } else if (hud || depth_only || state.depth_always) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::overlay;
      } else if (state.blend || state.multiply || !state.depth_write) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::blended;
      } else if (!producer_view_.present ||
                 (producer_view_.purpose != ::platform::ProducerPurpose::MainWorld &&
                  producer_view_.purpose != ::platform::ProducerPurpose::WorldZoom)) {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::wrong_view;
      } else {
        diag.producer_reason = mw34::temporal::TemporalKeyReason::no_lifetime;
      }
      record_temporal_draw_diag(draw, diag);
    }
    scene_.order.push_back({false, unsigned(draw_index)});
    add_draw(std::move(draw));
    observe_producer_draw(scene_.draws.back());
    if (sharp)
      ++gpu_sharp_draws_;
  }

#include "frame_submission.inc"
#include "lens_flare_runtime.inc"

  bool read_back(std::vector<uint32_t> *argb, int *width,
                 int *height) override {
    frame_trace::ScopedEvent readback_ev(
        frame_trace::EventKind::Scope, false, frame_trace::active_recorder(),
        png_readback_ ? frame_trace::kScopeReadbackPng : frame_trace::kScopeReadback, 0u);
    std::vector<uint8_t> bgra;
    unsigned w = 0, h = 0;
    flush();
    complete_local_light_packets();
    const auto capture = [&] { renderer_->capture_fullres_bgra(bgra, w, h); };
    // Ours (#781): optional PNG failures must not poison the render-worker queue.
    // Keep legacy BMP and held-frame exception behavior on the original branch.
    if (png_readback_ && worker_) {
      std::exception_ptr failure;
      worker_->call([&] {
        try { capture(); }
        catch (...) { failure = std::current_exception(); }
      });
      if (failure) std::rethrow_exception(failure);
    } else if (worker_)
      worker_->call(capture);
    else
      capture();
    if (bgra.empty()) {
      return false;
    }
    const mw34::display::Samples samples{quality_.samples_x,
                                         quality_.samples_y};
    *width = int(w / samples.x);
    *height = int(h / samples.y);
    if (samples.x == 1 && samples.y == 1) {
      argb->resize(std::size_t(w) * h);
      std::memcpy(argb->data(), bgra.data(), bgra.size());
      return true;
    }
    argb->assign(std::size_t(*width) * *height, 0);
    // Match the resident presenter's integer-grid SSAA resolve. The game-facing
    // readback and held frame keep their output dimensions and alpha contract.
    for (int y = 0; y < *height; ++y)
      for (int x = 0; x < *width; ++x) {
        std::uint32_t pixel = 0;
        for (unsigned channel = 0; channel < 4; ++channel) {
          unsigned sum = 0;
          for (unsigned sy = 0; sy < samples.y; ++sy)
            for (unsigned sx = 0; sx < samples.x; ++sx)
              sum += bgra[((y * samples.y + sy) * w + x * samples.x + sx) * 4 +
                          channel];
          const unsigned count = samples.x * samples.y;
          pixel |= ((sum + count / 2) / count) << (channel * 8);
        }
        (*argb)[std::size_t(y) * *width + x] = pixel;
      }
    return true;
  }

  bool hold_frame() override {
    return read_back(&held_, &held_width_, &held_height_);
  }
  bool restore_frame() override {
    if (mission_targets_unusable_)
      return false;
    ensure_extent();
    if (mission_targets_unusable_)
      return false;
    if (held_.empty() || unsigned(held_width_) != scene_.width ||
        unsigned(held_height_) != scene_.height) {
      return false;
    }
    const auto rgba = rgba_copy(held_);
    const auto handle =
        create_texture(held_width_, held_height_,
                       reinterpret_cast<const uint8_t *>(rgba.data()), 1);
    textures_[handle].held_copy = true;
    const auto old_view = viewport_;
    set_viewport(0, 0, held_width_, held_height_);
    const float w = float(held_width_), h = float(held_height_);
    const TLVertex quad[] = {{0, 0, 0, 1, 0xffffffff, 0, 0, 0},
                             {w, 0, 0, 1, 0xffffffff, 0, 1, 0},
                             {w, h, 0, 1, 0xffffffff, 0, 1, 1},
                             {0, h, 0, 1, 0xffffffff, 0, 0, 1}};
    DrawState copy{};
    copy.sharp = true;
    copy.texture = handle;
    copy.address_u = copy.address_v = 3;
    copy.depth_always = true;
    copy.depth_write = false;
    draw(Primitive::kFan, quad, 4, copy);
    release_texture(handle);
    viewport_ = old_view;
    return true;
  }
  void drop_frame() override { held_.clear(); }

#include "frame_presentation.inc"

private:
  // Ours (#781): retain the existing output-size resolve while containing optional
  // readback errors inside the worker job. The borrow never outlives read_back().
  bool read_png_pixels(std::vector<uint32_t>* pixels, int* width, int* height) override {
    png_readback_ = true;
    try {
      const bool captured = read_back(pixels, width, height);
      png_readback_ = false;
      return captured;
    } catch (...) {
      png_readback_ = false;
      throw;
    }
  }

  // Makes a texture slot and uploads its first pixels; create_texture is the
  // game's entry point, this one also says what the texture holds.
  int32_t create_sourced_texture(int width, int height, const uint8_t *rgba,
                                 vk::TextureSource source) {
    const auto handle = allocate_texture_slot(width, height, source);
    update_texture(handle, width, height, rgba);
    return handle;
  }

  int32_t allocate_texture_slot(int width, int height, vk::TextureSource source) {
    if (width <= 0 || height <= 0 || unsigned(width) > texture_limit_ ||
        unsigned(height) > texture_limit_) {
      throw std::runtime_error("Invalid mw3-re texture size");
    }
    const auto free =
        std::find_if(textures_.begin(), textures_.end(),
                     [](const Texture &entry) { return !entry.has_content(); });
    const auto handle = int32_t(free - textures_.begin());
    if (free == textures_.end()) {
      textures_.emplace_back();
    }
    auto &entry = textures_[handle];
    entry.width = unsigned(width);
    entry.height = unsigned(height);
    entry.source = source;
    mw34::materials::SurfaceKey active_key{};
    if (mw34::materials::get_active_surface_key(&active_key)) {
      entry.surface_key = active_key;
    }
    entry.group_load_epoch = group_load_epoch_;
    return handle;
  }

  void publish_texture_update(int32_t handle, const mw34::materials::SurfaceKey &source_key) {
    auto &entry = textures_.at(handle);
    entry.forget_derived_bindings();
    entry.surface_key = source_key;
    entry.group_load_epoch = group_load_epoch_;
    entry.version = ++texture_version_;
    entry.fixture_visual_key.reset();
    // Preload any matching world normal page once the texture's source identity
    // is published. No reference to entry is used after this point in case
    // later texture allocations reallocate textures_.
    if (source_key.hash != 0 && !mission_targets_refused_)
      prepared_preload_pending_ = true;
    if (lighting_.normals && source_key.hash != 0 && !mission_targets_refused_) {
      VisualFloatScope float_scope;
      preload_surface_normal(source_key);
    }
  }

  // Makes a texture slot whose texels stay in an image a loaded model owns.
  // PreparedModels keeps those images unchanged for as long as this renderer
  // exists, so the slot needs no copy (#1277). `set_source` points it at the image.
  template <class SetSource>
  int32_t create_model_texture(unsigned width, unsigned height, vk::TextureSource source,
                               SetSource set_source) {
    const auto handle = allocate_texture_slot(int(width), int(height), source);
    mw34::materials::SurfaceKey source_key{};
    mw34::materials::get_active_surface_key(&source_key);
    set_source(textures_.at(std::size_t(handle)));
    publish_texture_update(handle, source_key);
    return handle;
  }

  // The RGBA8 texels to send to the graphics card for a texture.
  std::vector<std::uint32_t> upload_pixels(int32_t handle) {
    auto &entry = textures_.at(std::size_t(handle));
    if (entry.prepared_image)
      return image_pixels(*entry.prepared_image);
    if (entry.prepared_normal)
      return entry.prepared_normal->pixels;
    if (entry.world_normal < 0 || entry.world_normal_reloaded)
      return entry.pixels.expand();
    // A world normal map is sent once and then only again if the card ran out of
    // memory and freed it (#496) or the send failed. Its first send gives up the
    // copy. If it is needed again, a card this short of memory may ask often, so
    // it is read once more and kept.
    if (!entry.pixels.empty())
      return entry.pixels.take();
    const auto &image = surface_normal_image(entry.world_normal);
    entry.pixels.store(image.pixels32.data(), image.pixels32.size(), entry.pack16);
    entry.world_normal_reloaded = true;
    return entry.pixels.expand();
  }

  int32_t create_owned_texture(int width, int height, std::vector<std::uint32_t> pixels,
                               vk::TextureSource source, mw34::texture_staging::Pack16 pack16) {
    const auto handle = allocate_texture_slot(width, height, source);
    mw34::materials::SurfaceKey source_key{};
    mw34::materials::get_active_surface_key(&source_key);
    if (pixels.size() != std::size_t(width) * height)
      throw std::runtime_error("Invalid mw3-re texture upload");
    auto &entry = textures_.at(handle);
    if (entry.scene_index != no_binding || entry.sharp_index != no_binding) {
      flush();
    }
    // The caller already owns this complete RGBA plane. Keep that allocation
    // instead of copying a second full image, unless it fits in 16 bits.
    entry.pixels.store(std::move(pixels), pack16);
    entry.pack16 = pack16;
    publish_texture_update(handle, source_key);
    return handle;
  }

  // Releases the GPU slots of alternate skin images whose texture set is no longer
  // owned by anything, plus slots queued by prepared_texture. Call only at a scene
  // boundary (no draw being emitted): release_texture flushes a scene that still
  // binds the slot, and a flush in the middle of emitting a draw leaves scene_
  // empty with a zero extent, so the draw's projection (fx * scene width / viewport)
  // becomes 0 and the tiled-light stage rejected the frame (c3m3 crash, #395).
  void retire_skin_textures() {
    for (auto it = prepared_skin_owners_.begin(); it != prepared_skin_owners_.end();) {
      if (!it->second.expired()) {
        ++it;
        continue;
      }
      const auto texture = prepared_textures_.find(it->first);
      if (texture != prepared_textures_.end()) {
        release_texture(texture->second);
        prepared_textures_.erase(texture);
      }
      it = prepared_skin_owners_.erase(it);
    }
    for (auto it = prepared_skin_normal_owners_.begin();
         it != prepared_skin_normal_owners_.end();) {
      if (!it->second.expired()) {
        ++it;
        continue;
      }
      const auto normal = prepared_normals_.find(it->first);
      if (normal != prepared_normals_.end()) {
        release_texture(normal->second);
        prepared_normals_.erase(normal);
      }
      it = prepared_skin_normal_owners_.erase(it);
    }
    for (const auto handle : retiring_skin_textures_)
      release_texture(handle);
    retiring_skin_textures_.clear();
  }
  int32_t prepared_texture(const ::platform::prepared::Image &image,
      const std::shared_ptr<const ::platform::prepared::Textures> &owner = {}) {
    auto found = prepared_textures_.find(&image);
    const auto skin_owner = prepared_skin_owners_.find(&image);
    // An alternate skin set can be evicted and a new one decoded at the same address
    // within one scene. The old slot still holds the old pixels and may be bound by
    // draws already in this scene, so it is queued for release at the next scene
    // boundary and this image gets a fresh slot.
    const bool stale_skin_slot = found != prepared_textures_.end() &&
                                 skin_owner != prepared_skin_owners_.end() &&
                                 skin_owner->second.lock() != owner;
    if (stale_skin_slot) {
      retiring_skin_textures_.push_back(found->second);
      prepared_textures_.erase(found);
      prepared_skin_owners_.erase(skin_owner);
      found = prepared_textures_.end();
    }
    if (found != prepared_textures_.end()) {
      // PreparedModels owns this immutable image across mission resource
      // resets. A real draw republishes its value identity in the new epoch.
      textures_.at(found->second).group_load_epoch = group_load_epoch_;
      return found->second;
    }
    // image_pixels widens the prepared RGB565 plane, alpha 255 (#518).
    constexpr auto pack16 = mw34::texture_staging::Pack16::r5g6b5;
    int32_t handle;
    if (owner) {
      // An alternate skin can be dropped from its cache while this slot is still
      // drawn, so the slot needs its own copy.
      handle = create_owned_texture(int(image.width), int(image.height), image_pixels(image),
                                    vk::TextureSource::prepared_skin, pack16);
    } else {
      handle = create_model_texture(image.width, image.height, vk::TextureSource::prepared_skin,
                                    [&](Texture &entry) {
                                      entry.prepared_image = &image;
                                      entry.pack16 = pack16;
                                    });
    }
    // The prepared reader preserves a declared hash without checking it. This
    // immutable slot gets an exact key from its complete visible RGB565 plane.
    textures_.at(handle).surface_key = prepared_fixture_key(image);
    prepared_textures_.emplace(&image, handle);
    if (owner)
      prepared_skin_owners_.emplace(&image, owner);
    return handle;
  }

  std::shared_ptr<const vk::ModelGeometry>
  prepared_geometry(const ::platform::prepared::Batch &batch) {
    const auto found = prepared_geometry_.find(&batch);
    if (found != prepared_geometry_.end())
      return found->second;
    auto geometry = std::make_shared<vk::ModelGeometry>();
    geometry->key = 0x4343000000000000ULL + prepared_geometry_.size() + 1;
    geometry->vertices.reserve(batch.vertices.size());
    for (const auto &vertex : batch.vertices)
      geometry->vertices.push_back({vertex[0], vertex[1], vertex[2], vertex[3],
                                    vertex[4], vertex[5], vertex[6],
                                    vertex[7]});
    geometry->bone_indices = batch.donor_indices;
    geometry->hash = 0xcbf29ce484222325ULL;
    const auto *bytes =
        reinterpret_cast<const uint8_t *>(geometry->vertices.data());
    for (size_t i = 0; i < geometry->vertices.size() * sizeof(vk::ModelVertex);
         ++i) {
      geometry->hash ^= bytes[i];
      geometry->hash *= 0x100000001b3ULL;
    }
    for (const auto index : geometry->bone_indices) {
      geometry->hash ^= index;
      geometry->hash *= 0x100000001b3ULL;
    }
    prepared_geometry_.emplace(&batch, geometry);
    return geometry;
  }

  void emit_prepared(const PreparedBatchDraw &source,
                     const ::platform::ModelDrawContext &context,
                     ::platform::CpuDrawDiagnostic &cpu_diagnostic) {
    VisualFloatScope guard;
    CpuInterval interval(cpu_profile_ ? &prepared_emit_ticks_ : nullptr);
    if (geometry_mode_ != cc::geometry::Mode::legacy &&
        (source.deformed.empty() || !source.donor_bones.empty())) {
      emit_gpu_prepared(source, context, prepared_fog());
      return;
    }
    if (geometry_mode_ != cc::geometry::Mode::legacy) {
      // First-refusal-wins: if the stock producer already counted a refusal
      // before begin_model_draw, keep its reason and interned name across all
      // late CPU prepared batches. Otherwise count prepared_cpu_deformation
      // once on the first CPU-deformed batch of this model invocation.
      if (cpu_diagnostic.reason == cc::geometry::CpuReason::none) {
        const auto *node = static_cast<const zcls::Node *>(context.node);
        const char *node_name = node ? node->name() : nullptr;
        const std::uintptr_t node_ptr = reinterpret_cast<std::uintptr_t>(node);
        const std::uint32_t node_serial = node ? node->serial : 0;
        const std::uintptr_t model_ptr =
            reinterpret_cast<std::uintptr_t>(node ? node->model : nullptr);
        ++geometry_statistics_.unsupported_models;
        const std::uint32_t name_id = cpu_census_.note_model(
            cc::geometry::CpuReason::prepared_cpu_deformation,
            group_load_epoch_, node_ptr, node_serial, model_ptr, node_name);
        cpu_diagnostic = {cc::geometry::CpuReason::prepared_cpu_deformation, name_id};
      }
      if (geometry_mode_ == cc::geometry::Mode::gpu) {
        ++geometry_statistics_.cpu_draw_calls;
        cpu_census_.note_draw(cpu_diagnostic.reason, cpu_diagnostic.name_id);
        throw std::runtime_error(cc::geometry::strict_draw_error(
            cpu_diagnostic.reason, cpu_census_.name_for(cpu_diagnostic.name_id)));
      }
      ++prepared_cpu_fallback_batches_;
    }
    const auto staged = prepared_draw_cache_.get(
        source, context, viewport_, scene_.width, scene_.height,
        prepared_geometry(*source.batch), lighting_.enabled,
        cpu_profile_ ? &prepared_cpu_ : nullptr, prepared_cache_enabled_);
    auto draw = staged->draw;
    draw.prepared_model = true;
    draw.producer_view = producer_view_;
    draw.main_camera_pass = main_camera_pass_;
    draw.scissor = producer_scissor();
    const auto texture = prepared_texture(*source.texture, source.texture_owner);
    apply_surface_material(draw, source, lighting_.normals, bridge_config_.parallax_materials,
                           group_load_epoch_, textures_.at(texture).version);
    draw.first = unsigned(scene_.vertices.size() / sizeof(TLVertex));
    draw.texture = int(bind_texture(texture, false));
    if (source.normal && lighting_.normals)
      draw.normal_texture =
          int(bind_texture(prepared_normal(*source.normal, source.normal_owner), false));
    scene_.vertices.insert(scene_.vertices.end(), staged->vertices.begin(),
                           staged->vertices.end());
    cpu_clipped_triangles_ += staged->clipped_triangles;
    if (draw.count) {
      if (geometry_mode_ != cc::geometry::Mode::legacy) {
        ++geometry_statistics_.cpu_draw_calls;
        cpu_census_.note_draw(cpu_diagnostic.reason, cpu_diagnostic.name_id);
      }
      apply_fixture_observation(draw, capture_fixture_prepared(source, texture));
      scene_.order.push_back({false, unsigned(scene_.draws.size())});
      add_draw(std::move(draw));
      observe_producer_draw(scene_.draws.back());
      ++prepared_batches_;
    }
  }
  void hemisphere_log_no_terrain() {
    if (hemisphere_requested_ && hemisphere_measuring_ && !hemisphere_logged_) {
      MW3_LOG(I, "[HEMISPHERE] id=%s off reason=no-terrain\n",
              hemisphere_lighting_id_.empty() ? "(empty)" :
                  hemisphere_lighting_id_.c_str());
      hemisphere_logged_ = true;
    }
  }

  bool measuring_terrain_albedo() const {
    return hemisphere_measuring_ && !terrain_albedo_.frozen() && !lab_preview_lighting_ &&
           producer_view_.purpose != ::platform::ProducerPurpose::WorldZoom;
  }

  void hemisphere_finish_scene() {
    if (terrain_albedo_.frozen())
      return;
    if (!renderer_ || producer_failed_ || !hemisphere_measuring_ ||
        lab_preview_lighting_) {
      terrain_albedo_.discard_sample();
      return;
    }
    VisualFloatScope float_scope;
    struct GroundTexels {
      std::uint64_t version;
      std::vector<std::uint32_t> pixels;
    };
    const auto ground_texels = [&](int handle) {
      return GroundTexels{textures_.at(handle).version, upload_pixels(handle)};
    };
    if (!terrain_albedo_.freeze(ground_texels))
      return;
    // The backend reads mutable lighting settings when it renders packets.
    // Finish all posted work before changing them.
    if (worker_)
      worker_->drain();
    lighting_.ground_albedo = terrain_albedo_.albedo();
    lighting_.ground_albedo_known = true;
    lighting_.hemisphere = true;
    lighting_.hemisphere_sky_gain = hemisphere_sky_gain_;
    lighting_.hemisphere_ground_gain = hemisphere_ground_gain_;
    mw34::sun::hemisphere_colours(lighting_);
    const auto displayed = display_lighting();
    renderer_->update_lighting_settings(displayed);
    MW3_LOG(I,
            "[HEMISPHERE] id=%s albedo=(%.4f,%.4f,%.4f) textures=%zu area=%.4f "
            "sky=(%.4f,%.4f,%.4f) ground=(%.4f,%.4f,%.4f) "
            "sky_gain=%.4f ground_gain=%.4f\n",
            hemisphere_lighting_id_.empty() ? "(empty)" : hemisphere_lighting_id_.c_str(),
            lighting_.ground_albedo[0], lighting_.ground_albedo[1],
            lighting_.ground_albedo[2], terrain_albedo_.texture_count(), terrain_albedo_.area(),
            displayed.hemisphere_sky[0], displayed.hemisphere_sky[1],
            displayed.hemisphere_sky[2], displayed.hemisphere_ground[0],
            displayed.hemisphere_ground[1], displayed.hemisphere_ground[2],
            lighting_.hemisphere_sky_gain, lighting_.hemisphere_ground_gain);
    hemisphere_logged_ = true;
  }

  mw34::sun::Settings display_lighting() const {
    // The Lab preview keeps stock lighting; the mission profile stays resolved in
    // lighting_ and returns as soon as the Lab closes.
    const auto &active = lab_preview_lighting_ ? base_lighting_ : lighting_;
    return mw34::sun::display_ambient(active, campaign_enabled_, display_hdr_);
  }

  void require_editor_producer() const {
    if (SDL_GetCurrentThreadID() != editor_thread_)
      throw std::logic_error("Core editor routing requires its producer thread");
  }

  // Scenes overlap on the GPU only with the render thread, so the single-threaded path
  // stays as it was (#1150). The renderer reads MW3_CC_SCENE_OVERLAP=0 or 1 itself;
  // that wins, for comparisons.
  void choose_scene_overlap() {
    if (worker_ && !std::getenv("MW3_CC_SCENE_OVERLAP"))
      renderer_->set_scene_overlap(true);
  }

  void initialize_renderer() {
    VisualFloatScope float_scope; // trying FSR runs AMD's code on this thread
    forget_hud();
    const bool replacing_renderer = bool(renderer_);
    if (renderer_) {
      // A normal scene reset retires the old device's owner on the producer.
      // Never turn a failed editor/device lifetime into automatic recovery.
      if (renderer_->editor_gpu_statistics().failed)
        throw std::runtime_error("Core editor failure prevents renderer reset");
      renderer_->detach_editor();
      editor_present_active_ = false;
    }
    display_hdr_ = sdlfe::lighting_uses_hdr(window_, display_mode_);
    if (display_mode_ != sdlfe::DisplayMode::automatic)
      MW3_LOG(I, "Core lighting: capture display override hdr=%d\n", display_hdr_ ? 1 : 0);
    if (upscaler_must_go())
      use_settings_without_upscaler();
    try {
      create_renderer(replacing_renderer);
    } catch (const mw34::fsr::Unavailable &error) {
      // A player's graphics card may not run FSR, which is no reason to refuse to start. The
      // development switch has nothing to fall back to and stays strict.
      if (!without_upscaler_)
        throw;
      MW3_LOG(W, "FSR cannot run on this computer: %s\n", error.what());
      use_settings_without_upscaler();
      create_renderer(replacing_renderer);
    }
  }

  // FSR failed in the last mission, so the saved anti-aliasing takes over.
  bool upscaler_must_go() const {
    return without_upscaler_ && renderer_ && renderer_->upscaler_failed();
  }

  void use_settings_without_upscaler() {
    MW3_LOG(W, "Using the chosen anti-aliasing at full resolution instead of FSR\n");
    quality_ = without_upscaler_->quality;
    bridge_config_ = without_upscaler_->bridge_config;
    without_upscaler_.reset();
    camera_history_scope_.reset(); // only the upscaler needed it
  }

  void create_renderer(bool replacing_renderer) {
    auto source = native_wsi_ ? sdl_surface(window_, window_state_tracker_)
                              : vk::Renderer::WindowSurface{};
    // Never migrate GPU handles across a recreated device: invalidate the old
    // device generation so mission targets must be reserved again before resuming.
    ++device_generation_;
    mission_targets_admitted_ = false;
    mission_targets_device_generation_ = 0;
    pending_canopy_update_ = {};
    canopy_reset_pending_ = true;
    renderer_ = std::make_unique<vk::Renderer>(
        vk::Renderer::ColorTarget::rgba8, std::move(source), quality_,
        !prepared_.empty() || geometry_mode_ != cc::geometry::Mode::legacy ||
            lighting_.enabled,
        display_lighting(),
        // #1003: draw-only terrain walls use the native geometry shaders
        // even when the original models stay on the CPU path.
        geometry_mode_ != cc::geometry::Mode::legacy || !terrain_detail_.empty(),
        bridge_config_);
    if (bridge_config_.temporal_inputs && replacing_renderer) {
      // Device recreation can happen after begin_drawn_frame. Retain only the
      // producer's completed clock, never snapshots containing old GPU handles.
      renderer_->camera_history = mw34::temporal::History{drawn_camera_frame_.completed_frame()};
      renderer_->invalidate_camera_history(mw34::temporal::Reset::transition);
    }
    renderer_->set_health_session(health_session_);
    choose_scene_overlap();
#ifndef MW3_PACKAGE_BUILD
    renderer_->set_optional_upload_cap_bytes(dev_zoom_cap_bytes_);
    renderer_->set_zoom_stats_enabled(dev_zoom_stats_enabled_);
#endif
    renderer_->set_lens_flare_sky(lens_flare_sky_enabled());
    renderer_->set_terrain_shadow_sources(terrain_shadow_sources(terrain_detail_));
    renderer_->producer_view_observer = producer_observer_;
    texture_limit_ = renderer_->max_texture_dimension(native_window_);
    renderer_->check_upscaler();
    if (!native_wsi_ && !renderer_->dxgi_presenting()) {
      throw std::runtime_error("Core Critical DXGI transport is unavailable");
    }
  }

  void ensure_extent() {
    require_producer_live();
    if (mission_targets_unusable_)
      return;
    if (reset_pending_) {
      if (benchmark_run_ && benchmark_run_->armed()) {
        benchmark_run_->invalidate(benchmark_run_->next_frame(benchmark_time_.value_or(0)),
                                   "renderer reset during playback");
        throw std::runtime_error("Benchmark renderer reset during playback");
      }
      drain();
      retired_draws_ += renderer_->draws;
      retired_soft_depth_copies_ += renderer_->soft_depth_copy_count;
      retired_presents_ += renderer_->resident_presents;
      retired_quality_ = quality_statistics();
      retired_model_draws_ += renderer_->model_draws;
      retired_model_uploads_ += renderer_->model_uploads;
      retired_lit_draws_ += renderer_->sun_world_draws +
                            renderer_->sun_model_draws +
                            renderer_->sun_tl_draws;
      retired_normal_draws_ += renderer_->normal_draws;
      retired_geometry_buffers_ += renderer_->retired_model_buffers;
      const auto pressure = renderer_->memory_pressure;
      if (!benchmark_run_) retire_memory_pressure(pressure);  // a benchmark carries it over instead
      initialize_renderer();
      if (benchmark_run_) renderer_->memory_pressure = pressure;
      submitted_textures_.clear();
      cleared_receipts_.clear();
      receipts_to_restore_.clear();
      invalidate_blast_sheets_readiness("renderer-reset");
      window_bound_ = false;
      resident_width_ = resident_height_ = 0;
      resident_mission_targets_ = false;
      resident_frontend_ = false;
      failed_resize_extent_ = {};
      scene_ = {};
      scene_.frontend_canvas = frontend_canvas_scope_;
      invalidate_scene_bindings();
      present_window_width_ = present_window_height_ = 0;
      reset_pending_ = false;
      apply_pending_test_switches();
    }
    if (mission_world_loaded_ && !mission_targets_refused_ &&
        !mission_targets_unusable_ && renderer_ && !benchmark_run_ &&
        (!mission_targets_admitted_ ||
         mission_targets_device_generation_ != device_generation_)) {
      const auto [target_w, target_h] =
          resolve_mission_target_extent(mission_target_width_, mission_target_height_);
      const auto result = prepare_mission_targets_sync(target_w, target_h);
      if (result == vk::Renderer::MissionTargetPrepResult::out_of_device_memory) {
        mark_mission_targets_unusable();
        return;
      }
      mission_targets_admitted_ = true;
      mission_targets_device_generation_ = device_generation_;
    }
    scene_.detail_settings = surface_detail_settings();
    scene_.world_wetness = world_wetness_;  // ours (#997)
    scene_.world_rain_clock = rain_clock_valid_ ? std::fmod(rain_clock_, 600.0f) : 0.0f;
    scene_.lightning = lightning_;
    {
      // Every scene start, canvas scenes included, runs here on the guest
      // thread. Converting the host clock to seconds and rebasing it raise
      // FE_INEXACT, which the guest can observe; keep that host-only.
      VisualFloatScope fp_guard;
      // Ours (#781): benchmark playback retains its original timestamp/counter path.
      if (benchmark_time_ || (benchmark_run_ && benchmark_run_->armed())) {
        scene_.detail_time = mw34::detail::presentation_time(
            detail_frame_++, bridge_config_.detail_fixed_time, benchmark_time_);
      } else if (photo_detail_time_.held()) {
        scene_.detail_time = photo_detail_time_.sample(0.0);
      } else {
        scene_.detail_time = photo_detail_time_.sample(mw34::detail::presentation_time(
            detail_frame_++, bridge_config_.detail_fixed_time, benchmark_time_));
      }
    }
    if (scene_.width) {
      return;
    }
    int width = 0, height = 0;
    if (native_wsi_ && window_state_tracker_) {
      const auto state = window_state_tracker_->sample_and_get();
      width = state.drawable_width;
      height = state.drawable_height;
    } else {
      SDL_GetWindowSizeInPixels(window_, &width, &height);
    }
    if (width <= 0 || height <= 0) {
      width = resident_width_ ? int(resident_width_) : 640;
      height = resident_height_ ? int(resident_height_) : 480;
    }
    const auto fit = sdlfe::fit_rect(float(width), float(height),
                                     shape_ ? *shape_ : sdlfe::FrameShape{});
    const unsigned next_width = unsigned(std::max(1.0f, fit.w));
    const unsigned next_height = unsigned(std::max(1.0f, fit.h));
    scene_.frontend_canvas = frontend_canvas_scope_;
    const bool require_mission =
        mission_world_loaded_ && !mission_targets_refused_ &&
        !mission_targets_unusable_ && !benchmark_run_ && !scene_.frontend_canvas;
    const bool has_resident = resident_width_ != 0 && resident_height_ != 0;
    const bool size_changed =
        !has_resident || next_width != resident_width_ || next_height != resident_height_;
    // Reuse an already-usable equal-size target for menu frames when doing so
    // cannot disturb a parked mission reservation, avoiding a second full
    // menu-sized target allocation under low memory.
    const bool reuse_resident_for_menu =
        scene_.frontend_canvas && has_resident && !size_changed &&
        (resident_frontend_ || resident_mission_targets_ || !mission_world_loaded_);
    if (reuse_resident_for_menu)
      scene_.frontend_canvas = resident_frontend_;
    const bool frontend_changed = has_resident && (scene_.frontend_canvas != resident_frontend_);
    const bool needs_mission_transition =
        require_mission && (!resident_mission_targets_ || resident_frontend_);
    if (renderer_ && (size_changed || frontend_changed || needs_mission_transition) &&
        (has_resident || require_mission)) {
      const bool same_failed_extent =
          failed_resize_extent_.active &&
          failed_resize_extent_.width == next_width &&
          failed_resize_extent_.height == next_height &&
          failed_resize_extent_.frontend == scene_.frontend_canvas &&
          failed_resize_extent_.require_mission == require_mission &&
          failed_resize_extent_.device_generation == device_generation_;
      if (same_failed_extent && has_resident &&
          (!require_mission || resident_mission_targets_)) {
        scene_.width = resident_width_;
        scene_.height = resident_height_;
        scene_.frontend_canvas = resident_frontend_;
        scene_.has_depth = true;
        return;
      }
      const auto outcome = try_resize_target_sync(
          next_width, next_height, scene_.frontend_canvas, require_mission);
      resident_mission_targets_ = outcome.mission_targets_active;
      resident_frontend_ = outcome.frontend_active;
      if (outcome.result == vk::Renderer::MissionTargetPrepResult::out_of_device_memory) {
        if (!outcome.usable && mission_world_loaded_ && !benchmark_run_) {
          failed_resize_extent_ = {};
          mark_mission_targets_unusable();
          return;
        }
        if (outcome.usable && outcome.scene_width && outcome.scene_height) {
          resident_width_ = outcome.scene_width;
          resident_height_ = outcome.scene_height;
        }
        failed_resize_extent_ = {next_width, next_height, scene_.frontend_canvas,
                                 require_mission, device_generation_, true};
        MW3_LOG(W,
                "Core renderer: resize to %ux%u refused (out of video memory); "
                "keeping %ux%u\n",
                next_width, next_height, resident_width_, resident_height_);
        scene_.width = resident_width_;
        scene_.height = resident_height_;
        scene_.frontend_canvas = resident_frontend_;
        scene_.has_depth = true;
        return;
      }
      failed_resize_extent_ = {};
      resident_width_ = next_width;
      resident_height_ = next_height;
      if (!resident_frontend_ && resident_mission_targets_) {
        committed_mission_target_width_ = mission_target_width_;
        committed_mission_target_height_ = mission_target_height_;
      }
      scene_.width = next_width;
      scene_.height = next_height;
      scene_.frontend_canvas = resident_frontend_;
      scene_.has_depth = true;
      append_clear(true, 0, 0, 0);
      return;
    }
    scene_.width = next_width;
    scene_.height = next_height;
    scene_.has_depth = true;
    if (scene_.width != resident_width_ || scene_.height != resident_height_) {
      if (worker_)
        worker_->drain();
      resident_frontend_ = scene_.frontend_canvas;
      resident_mission_targets_ = false;
      append_clear(true, 0, 0, 0);
    }
  }

  void append_clear(bool color, uint8_t red, uint8_t green, uint8_t blue) {
    vk::Clear clear{color ? 3U : 2U,
                    {red / 255.f, green / 255.f, blue / 255.f, 1},
                    0,
                    {{{0, 0}, {scene_.width, scene_.height}}}};
    scene_.order.push_back({true, unsigned(scene_.clears.size())});
    scene_.clears.push_back(std::move(clear));
  }

  void prune_native_geometry() {
    ++native_geometry_prune_passes_;
    for (auto iterator = native_geometry_.begin();
         iterator != native_geometry_.end();) {
      if (iterator->second.source.expired())
        iterator = native_geometry_.erase(iterator);
      else
        ++iterator;
    }
  }

  // The once-per-scene cleanup. A mission keeps thousands of preloaded entries, and looking
  // at every one at each scene start took about 2.5% of the main thread's time. This looks
  // at the next few entries instead and continues where the last scene stopped. One pass over
  // 5,000 entries takes about 80 scenes, so a dead entry's copy in main memory can stay that
  // much longer. It is never drawn meanwhile, because a lookup checks the source again. A
  // cache miss keeps the full scan above.
  void prune_native_geometry_slice() {
    ++native_geometry_prune_passes_;
    constexpr std::size_t entries_per_scene = 64;
    auto iterator = native_geometry_.lower_bound(native_geometry_prune_cursor_);
    for (std::size_t checked = 0;
         checked < entries_per_scene && iterator != native_geometry_.end(); ++checked) {
      if (iterator->second.source.expired())
        iterator = native_geometry_.erase(iterator);
      else
        ++iterator;
    }
    const bool reached_the_end = iterator == native_geometry_.end();
    native_geometry_prune_cursor_ = reached_the_end ? 0 : iterator->first;
  }

  std::shared_ptr<const vk::ModelGeometry> native_model_geometry(const std::shared_ptr<const cc::geometry::Resource> &source) {
    const auto found = native_geometry_.find(source->identity);
    if (found != native_geometry_.end() &&
        !found->second.source.expired() && found->second.geometry)
      return found->second.geometry;
    // Cache misses still reclaim dead snapshots before allocating replacements.
    prune_native_geometry();
    auto &cached = native_geometry_[source->identity];
    if (!cached.geometry) {
      cached.source = source;
      auto geometry = std::make_shared<vk::ModelGeometry>();
      geometry->key = 0x4700000000000000ULL | source->identity;
      geometry->vertices = source->vertices;
      geometry->indices = source->indices;
      geometry->source = source;
      geometry->hash = 0xcbf29ce484222325ULL;
      const auto hash = [&](const void *data, std::size_t bytes) {
        const auto *input = static_cast<const unsigned char *>(data);
        for (std::size_t i = 0; i < bytes; ++i) {
          geometry->hash ^= input[i];
          geometry->hash *= 0x100000001b3ULL;
        }
      };
      hash(geometry->vertices.data(),
           geometry->vertices.size() * sizeof(vk::ModelVertex));
      hash(geometry->indices.data(),
           geometry->indices.size() * sizeof(std::uint32_t));
      cached.geometry = std::move(geometry);
    }
    return cached.geometry;
  }

  void preload_native_model_geometry(const std::vector<const zcls::Node *> &nodes) {
    VisualFloatScope guard;
    if (!renderer_ || (geometry_mode_ != cc::geometry::Mode::gpu &&
                       geometry_mode_ != cc::geometry::Mode::partial))
      return;
    std::unordered_set<zmod::Model *> seen_models;
    for (const auto *node : nodes) {
      if (renderer_->preload_stopped())
        break;
      if (!node->model)
        continue;
      // Prepared-owned nodes never enter the native GPU draw path.
      ::platform::ModelDrawContext binding_context;
      binding_context.node = node;
      if (prepared_.has_binding(binding_context))
        continue;
      auto &model = *node->model;
      if (!seen_models.insert(&model).second)
        continue;
      if (!zmod::rigid_source_supported(model, zmod::RigidGeometryEligibility{}))
        continue;
      if (model.render_geometry) {
        bool materials_match = model.render_materials.size() == model.count(0x10);
        if (materials_match) {
          for (size_t index = 0; index < model.render_materials.size(); ++index) {
            if (model.render_materials[index] != model.polygons[index].material) {
              materials_match = false;
              break;
            }
          }
        }
        if (!materials_match) {
          model.invalidate_render_geometry();
        }
      }
      if (!model.render_geometry) {
        auto registered = zmod::register_rigid_source(model);
        model.render_geometry = std::move(registered.resource);
        model.render_materials = std::move(registered.original_materials);
      }
      const auto geometry = native_model_geometry(model.render_geometry);
      preload_checkpoint();
      renderer_->preload_model_geometry(*geometry);
    }
  }

  static std::vector<const zcls::Node *> ordered_live_nodes() {
    std::vector<const zcls::Node *> nodes;
    std::unordered_set<const zcls::ListItem *> visited;
    for (auto *item = zcls::list_head(zcls::kAllNodes); item; item = item->next) {
      if (!visited.insert(item).second)
        throw std::runtime_error("Malformed cycle detected in kAllNodes list");
      // Allocated MechLib nodes belong to this canonical list without the
      // serialized world-file kNodeLive bit. Never filter on that bit.
      if (!item->removable && item->node)
        nodes.push_back(item->node);
    }
    const auto *player = mech3::world().mission_player
                             ? mech3::world().mission_player : mech3::world().player;
    const auto *player_node = player ? static_cast<const zcls::Node *>(player->target_node) : nullptr;
    const auto player_asset = player_node ? player_node->source_asset : nullptr;
    const auto position = [](const zcls::Node *node) {
      std::array<double, 3> point{};
      // Read existing local transforms; selection must not update native poses
      // or camera state. Unknown/shared ancestry gets a stable lower priority.
      for (unsigned depth = 0; node && depth < 128; ++depth) {
        if (node->cls() == 5 && node->data) {
          const auto *data = static_cast<const zcls::Object3d *>(node->data);
          const auto x = point[0], y = point[1], z = point[2];
          for (unsigned axis = 0; axis < 3; ++axis)
            point[axis] = x * data->get<float>(0x30 + axis * 4) +
                          y * data->get<float>(0x3c + axis * 4) +
                          z * data->get<float>(0x48 + axis * 4) +
                          data->get<float>(0x54 + axis * 4);
        }
        if (!node->parent_count())
          return point;
        if (node->parent_count() != 1 || !node->parents)
          break;
        node = node->parents[0];
      }
      return std::array<double, 3>{std::numeric_limits<double>::infinity(), 0, 0};
    };
    const auto origin = position(player_node);
    const auto rank = [&](const zcls::Node *node) {
      const bool player_owned = player_asset && node->source_asset &&
                                player_asset->name == node->source_asset->name;
      const auto point = position(node);
      double distance = 0;
      for (unsigned axis = 0; axis < 3; ++axis) {
        const auto delta = point[axis] - origin[axis];
        distance += delta * delta;
      }
      if (!std::isfinite(distance))
        distance = std::numeric_limits<double>::infinity();
      return std::make_pair(player_owned ? 0 : 1, distance);
    };
    std::stable_sort(nodes.begin(), nodes.end(), [&](const auto *left, const auto *right) {
      return rank(left) < rank(right);
    });
    return nodes;
  }

  static std::vector<std::string>
  live_node_source_assets(const std::vector<const zcls::Node *> &nodes) {
    std::vector<std::string> assets;
    std::set<std::string> seen;
    for (const auto *node : nodes)
      if (node->source_asset && !node->source_asset->name.empty() &&
          seen.insert(node->source_asset->name).second)
        assets.push_back(node->source_asset->name);
    return assets;
  }

  // Selected per-instance skin indices for each live prepared asset. Zero is the
  // primary texture set, which resources_for_assets already covers.
  static std::map<std::string, std::set<int32_t>>
  live_node_skin_indices(const std::vector<const zcls::Node *> &nodes) {
    std::map<std::string, std::set<int32_t>> skins;
    for (const auto *node : nodes)
      if (node->source_asset && !node->source_asset->name.empty() &&
          node->prepared_skin_index != 0)
        skins[node->source_asset->name].insert(node->prepared_skin_index);
    return skins;
  }

  std::vector<int32_t>
  live_native_texture_handles(const std::vector<const zcls::Node *> &nodes) const {
    std::vector<int32_t> handles;
    std::set<int32_t> seen;
    const auto append = [&](const zimg::TextureEntry *texture) {
      if (!texture || !texture->surface)
        return;
      const auto handle = static_cast<const zvid::D3DTexture *>(texture->surface)->handle;
      if (handle < 0 || std::size_t(handle) >= textures_.size())
        return;
      const auto &slot = textures_[std::size_t(handle)];
      if (slot.has_content() && slot.group_load_epoch == group_load_epoch_ &&
          slot.surface_key.hash && seen.insert(handle).second)
        handles.push_back(handle);
    };
    for (const auto *node : nodes) {
      if (!node->model || !node->model->polygons)
        continue;
      ::platform::ModelDrawContext context;
      context.node = node;
      if (prepared_.has_binding(context))
        continue; // These original albedos never reach the replaced draw path.
      for (std::size_t index = 0; index < node->model->count(0x10); ++index) {
        const auto *material = node->model->polygons[index].material;
        if (!material || !(material->flags & 1))
          continue;
        append(material->texture);
        if ((material->flags & 4) && material->cycle && material->cycle->textures)
          for (std::size_t frame = 0; frame < material->cycle->added; ++frame)
            append(material->cycle->textures[frame]);
      }
    }
    return handles;
  }

  enum class PreloadTextureStage { prepared, world, native, effects };
  struct PendingTextureReceipt {
    std::uint64_t key{};
    std::array<std::uint64_t, 3> stamp{};
    std::uint64_t bytes{};
    PreloadTextureStage stage{};
  };
  // The mission preload runs on the game thread inside the mission-load session
  // and can take several seconds. Pump window messages between uploads so
  // Windows does not mark the game "Not responding". The observer only pumps
  // events and draws its own loading window; it never touches this renderer.
  // Outside a loading session the call is a no-op.
  static void preload_checkpoint() noexcept { ::platform::loading::checkpoint(); }

  // Has the driver compile the scene's shaders while the mission loads, not when an
  // effect is first seen in play. Pipelines already built cost nothing here.
  void warm_scene_pipelines() {
    if (!renderer_ || producer_failed_)
      return;
    VisualFloatScope float_scope;
    if (worker_)
      worker_->drain();
    renderer_->begin_preload();
    struct PreloadGuard {
      vk::Renderer &renderer;
      ~PreloadGuard() { renderer.end_preload(); }
    } preload_guard{*renderer_};
    for (std::size_t index = 0; renderer_->warm_scene_pipeline(index); ++index)
      preload_checkpoint();
  }

  void preload_texture_handle(int32_t handle, PreloadTextureStage stage,
                              std::vector<PendingTextureReceipt> &pending) {
    preload_checkpoint();
    const std::uint64_t texture_key = std::uint64_t(handle) * 2 + 1;
    const auto &entry = textures_.at(std::size_t(handle));
    const unsigned texture_width = entry.width;
    const unsigned texture_height = entry.height;
    const std::uint64_t texture_version = entry.version;
    const std::array<std::uint64_t, 3> receipt_stamp{
        texture_version, texture_width, texture_height};
    const auto existing_receipt = submitted_textures_.find(texture_key);
    if (existing_receipt != submitted_textures_.end() &&
        existing_receipt->second == receipt_stamp)
      return;

    for (const auto &receipt : pending)
      if (receipt.key == texture_key && receipt.stamp == receipt_stamp)
        return;
    // Reserve the host receipt before accepting GPU work. Publication waits
    // until explicit successful finalization, including earlier cap flushes.
    if (pending.size() == pending.capacity())
      pending.reserve(std::max<std::size_t>(16, pending.size() * 2));
    const std::uint64_t staged_bytes =
        std::uint64_t(texture_width) * texture_height * sizeof(std::uint32_t);
    vk::TextureRef texture_ref{texture_key,
                               texture_version,
                               texture_width,
                               texture_height,
                               vk::TexFormat::rgba8888,
                               {},
                               upload_pixels(handle),
                               entry.source,
                               entry.pack16};
    if (!renderer_->preload_texture(texture_ref)) {
      preload_test_state_.failed_texture_handle = handle;
      // Not sent: a world normal map that gave up its copy gets it back, so its
      // first draw does not have to read the pack again.
      auto &unsent = textures_.at(std::size_t(handle));
      if (unsent.world_normal >= 0 && unsent.pixels.empty())
        unsent.pixels.store(std::move(texture_ref.pixels32), unsent.pack16);
      return;
    }
    pending.push_back({texture_key, receipt_stamp, staged_bytes, stage});
    if (!renderer_->texture_completed(texture_key, texture_version, texture_width, texture_height)) {
      ++preload_test_state_.pending_texture_receipt_observations;
      const auto published = submitted_textures_.find(texture_key);
      if (published != submitted_textures_.end() && published->second == receipt_stamp)
        ++preload_test_state_.premature_texture_receipts;
    }
  }

  // Warming is optional. Budget/OOM stops the mission's remaining warmup;
  // real draws retain their existing lazy upload path and exact cache keys.
  // One texture memory line per mission, once its world preload is done (#518).
  void log_mission_texture_memory() {
    if (!renderer_)
      return;
    // The preload's early returns (nothing pending, stopped, producer failed)
    // skip its own drain, and the worker may still be using the renderer.
    if (worker_)
      worker_->drain();
    VisualFloatScope float_scope;
    renderer_->log_texture_memory("mission preload");
    ++texture_memory_log_count_;
  }

  void preload_mission_normal_textures() {
    VisualFloatScope guard;
    if (mission_targets_refused_) {
      surface_normals_.preload_pending = false;
      prepared_preload_pending_ = false;
      return;
    }
    const bool world_normals = surface_normals_.preload_pending &&
                               lighting_.enabled && lighting_.normals;
    const bool prepared_assets = prepared_preload_pending_ && !prepared_.empty();
    const bool blast_sheets_pending = blast_sheets_preload_eligible();
    if (!surface_normals_.preload_pending && !prepared_preload_pending_ &&
        !blast_sheets_pending)
      return;
    surface_normals_.preload_pending = false;
    prepared_preload_pending_ = false;
    if (!renderer_ || producer_failed_ || renderer_->preload_stopped())
      return;
    struct PreloadTimingGuard {
      const bool enabled;
      std::chrono::steady_clock::time_point start_time{};

      explicit PreloadTimingGuard(bool is_enabled) : enabled(is_enabled) {
        if (!enabled)
          return;
        start_time = std::chrono::steady_clock::now();
        const auto start_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                start_time.time_since_epoch())
                .count();
        MW3_LOG(I, "[PRELOAD_TIMING] start_us=%lld\n",
                static_cast<long long>(start_us));
      }

      ~PreloadTimingGuard() {
        if (!enabled)
          return;
        const auto end_time = std::chrono::steady_clock::now();
        const auto end_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                end_time.time_since_epoch())
                .count();
        const auto elapsed_us =
            std::chrono::duration_cast<std::chrono::microseconds>(
                end_time - start_time)
                .count();
        MW3_LOG(I, "[PRELOAD_TIMING] end_us=%lld elapsed_us=%lld\n",
                static_cast<long long>(end_us),
                static_cast<long long>(elapsed_us));
      }
    } timing_guard{producer_resource_timing_.enabled};
    if (worker_)
      worker_->drain();
    if (reset_pending_)
      ensure_extent();
    forget_hud();
    renderer_->begin_preload();
    struct PreloadGuard {
      vk::Renderer &renderer;
      ~PreloadGuard() { renderer.end_preload(); }
    } preload_guard{*renderer_};
    struct ActiveKeyGuard {
      mw34::materials::SurfaceKey key{};
      bool active = mw34::materials::get_active_surface_key(&key);
      ActiveKeyGuard() { mw34::materials::clear_active_surface_key(); }
      ~ActiveKeyGuard() {
        if (active)
          mw34::materials::set_active_surface_key(key);
        else
          mw34::materials::clear_active_surface_key();
      }
    } key_guard;
    std::uint64_t prepared_bytes = 0, world_bytes = 0, native_bytes = 0;
    std::uint64_t prepared_cpu_nanoseconds = 0;
    const auto prepared_cpu_target = producer_resource_timing_.enabled
                                         ? &prepared_cpu_nanoseconds
                                         : nullptr;
    std::vector<PendingTextureReceipt> pending_receipts;
    std::size_t matched_assets = 0, albedos = 0, normals = 0, native_count = 0;
    try {
      const auto nodes = ordered_live_nodes();
      const auto assets = live_node_source_assets(nodes);
      const auto skin_indices = live_node_skin_indices(nodes);
      const auto native_handles = live_native_texture_handles(nodes);
      auto normal_handles = native_handles;
      if (world_normals) {
        // Live nearby pages go first. Retain the previous ample-memory sweep
        // for other authenticated source pages to keep the first-turn win;
        // native albedo images themselves still require a live reference.
        std::set<int32_t> seen(normal_handles.begin(), normal_handles.end());
        const auto source_count = textures_.size();
        for (std::size_t index = 0; index < source_count; ++index) {
          const auto &slot = textures_[index];
          if (slot.has_content() && slot.group_load_epoch == group_load_epoch_ &&
              slot.surface_key.hash && seen.insert(int32_t(index)).second)
            normal_handles.push_back(int32_t(index));
        }
      }
      preload_test_state_.ordered_prepared_assets = assets;
      preload_test_state_.ordered_native_handles = native_handles;
      native_count = native_handles.size();

      // Finish each player/nearby prepared asset before moving to the next:
      // distant model albedos cannot consume the player's normal-map allowance.
      if (prepared_assets) {
        for (const auto &asset : assets) {
          if (renderer_->preload_stopped())
            break;
          const auto resources = prepared_.resources_for_assets({asset});
          matched_assets += resources.matched_source_assets;
          albedos += resources.textures.size();
          normals += lighting_.enabled && lighting_.normals ? resources.normals.size() : 0;
          if (geometry_mode_ == cc::geometry::Mode::gpu ||
              geometry_mode_ == cc::geometry::Mode::partial)
            for (const auto *batch : resources.rigid_batches) {
              if (renderer_->preload_stopped())
                break;
              std::shared_ptr<const vk::ModelGeometry> geometry;
              {
                mw34::timing::ScopedDuration cpu_timer(prepared_cpu_target);
                geometry = prepared_geometry(*batch);
              }
              preload_checkpoint();
      renderer_->preload_model_geometry(*geometry);
            }
          for (const auto *image : resources.textures) {
            if (renderer_->preload_stopped())
              break;
            int32_t handle;
            {
              mw34::timing::ScopedDuration cpu_timer(prepared_cpu_target);
              handle = prepared_texture(*image);
            }
            preload_texture_handle(handle, PreloadTextureStage::prepared, pending_receipts);
          }
          if (lighting_.enabled && lighting_.normals)
            for (const auto *normal : resources.normals) {
              if (renderer_->preload_stopped())
                break;
              int32_t handle;
              {
                mw34::timing::ScopedDuration cpu_timer(prepared_cpu_target);
                handle = prepared_normal(*normal);
              }
              preload_texture_handle(handle, PreloadTextureStage::prepared, pending_receipts);
            }
          // A selected skin replaces primary albedo and optional normals. Resolve it
          // through the same skin cache and prepared texture slots the draw uses,
          // so its first appearance reuses these uploads. A missing or invalid
          // skin resolves to nothing and draws the primary set warmed above.
          const auto selected_skins = skin_indices.find(asset);
          if (selected_skins != skin_indices.end())
            for (const auto skin_index : selected_skins->second) {
              if (renderer_->preload_stopped())
                break;
              std::shared_ptr<const PreparedSkinVisual> visual;
              {
                mw34::timing::ScopedDuration cpu_timer(prepared_cpu_target);
                visual = prepared_.resolve_skin_visual(asset, skin_index);
              }
              if (!visual)
                continue;
              const std::shared_ptr<const ::platform::prepared::Textures> skin(
                  visual, &visual->textures);
              std::set<std::uint32_t> bound_images(skin->bindings.begin(), skin->bindings.end());
              for (const auto image_index : bound_images) {
                if (renderer_->preload_stopped())
                  break;
                int32_t handle;
                {
                  mw34::timing::ScopedDuration cpu_timer(prepared_cpu_target);
                  handle = prepared_texture(skin->images.at(image_index), skin);
                }
                preload_texture_handle(handle, PreloadTextureStage::prepared, pending_receipts);
                ++albedos;
              }
              if (lighting_.enabled && lighting_.normals) {
                const auto &bindings = visual->normals.bindings;
                const std::set<std::uint32_t> bound_normals(bindings.begin(), bindings.end());
                for (const auto normal_index : bound_normals) {
                  if (renderer_->preload_stopped())
                    break;
                  if (normal_index == ::platform::prepared::no_normal)
                    continue;
                  int32_t handle;
                  {
                    mw34::timing::ScopedDuration cpu_timer(prepared_cpu_target);
                    handle = prepared_normal(visual->normals.images.at(normal_index), skin);
                  }
                  preload_texture_handle(handle, PreloadTextureStage::prepared, pending_receipts);
                  ++normals;
                }
              }
            }
        }
      }
      if (world_normals && !renderer_->preload_stopped()) {
        surface_normals_load();
        // Copy the keys first: creating a normal handle can reallocate textures_.
        // Normals already uploaded keep their GPU handle, so skip them; this is
        // what stops the first world scene from re-reading every page (issue 461).
        std::vector<mw34::materials::SurfaceKey> keys;
        keys.reserve(normal_handles.size());
        for (const auto handle : normal_handles) {
          const auto key = textures_[std::size_t(handle)].surface_key;
          const auto known = surface_normals_.cache.bindings.find(key);
          if (known != surface_normals_.cache.bindings.end() &&
              (known->second < 0 || surface_normal_textures_.count(known->second)))
            continue;
          keys.push_back(key);
        }
        // Each page is read once and its images upload while it is resident, so
        // surface_normal_texture() never has to read the page again.
        // Page reads are timed where they happen (surface_normal_image() for
        // uploads); this loop is not wrapped so upload time isn't counted as decode.
        std::set<int> seen;
        surface_normals_.cache.preload_keys_grouped(
            keys,
            [&](int index) {
              surface_normals_.peak_decoded_bytes = std::max(
                  surface_normals_.peak_decoded_bytes, surface_normals_.cache.world_bytes);
              if (renderer_->preload_stopped() || !seen.insert(index).second)
                return;
              preload_texture_handle(surface_normal_texture(index), PreloadTextureStage::world,
                                     pending_receipts);
            },
            [&] { return renderer_->preload_stopped(); });
      }
      preload_native_model_geometry(nodes);
      for (const auto handle : native_handles) {
        if (renderer_->preload_stopped())
          break;
        preload_texture_handle(handle, PreloadTextureStage::native, pending_receipts);
      }
      // A renderer reset forgets every upload, so the sheets go up again with the
      // next mission's preload rather than at that mission's first blast.
      if (blast_sheets_loading_eligible() &&
          (blast_sheets_state_ == BlastSheetsState::prepared ||
           blast_sheets_state_ == BlastSheetsState::ready))
        for (const auto handle : blast_sheet_textures_) {
          if (renderer_->preload_stopped())
            break;
          if (handle < 0 || std::size_t(handle) >= textures_.size() ||
              !textures_[std::size_t(handle)].has_content())
            break;
          preload_texture_handle(handle, PreloadTextureStage::effects, pending_receipts);
        }
    } catch (const std::bad_alloc &) {
      renderer_->stop_preload_host_allocation();
    }
    // Queue/fence failures remain visible outside optional host-allocation handling.
    renderer_->finalize_preload();
    try {
      for (const auto &receipt : pending_receipts) {
        if (!renderer_->texture_completed(receipt.key, receipt.stamp[0],
                                          unsigned(receipt.stamp[1]), unsigned(receipt.stamp[2])))
          continue;
        submitted_textures_[receipt.key] = receipt.stamp;
        switch (receipt.stage) {
        case PreloadTextureStage::prepared:
          prepared_bytes += receipt.bytes;
          break;
        case PreloadTextureStage::world:
          world_bytes += receipt.bytes;
          break;
        case PreloadTextureStage::native:
          native_bytes += receipt.bytes;
          break;
        case PreloadTextureStage::effects:
          break;  // the blast sheets: a fixed size, not part of the mission's texture report
        }
      }
    } catch (const std::bad_alloc &) {
      renderer_->stop_preload_host_allocation();
    }
    refresh_blast_sheets_readiness();
    preload_test_state_.prepared_staged_bytes += prepared_bytes;
    preload_test_state_.world_normal_staged_bytes += world_bytes;
    preload_test_state_.native_staged_bytes += native_bytes;
    if (renderer_->preload_stopped() && !preload_test_state_.stop_log_lines) {
      const auto &info = renderer_->preload_stop_info();
      MW3_LOG(W,
                   "[PRELOAD] stopped reason=%s result=%d heap=%u requested=%llu "
                   "usage=%llu budget=%llu headroom=%llu; remaining=lazy\n",
                   vk::preload_stop_reason_name(info.reason), int(info.vk_result), info.heap_index,
                   (unsigned long long)info.requested_bytes, (unsigned long long)info.heap_usage_bytes,
                   (unsigned long long)info.heap_budget_bytes, (unsigned long long)info.headroom_bytes);
      ++preload_test_state_.stop_log_lines;
    }
    if (producer_resource_timing_.enabled)
      MW3_LOG(I,
                   "[RESOURCE_TIMING] owner=producer stage=prepared_preload "
                   "source_assets=%zu albedos=%zu normals=%zu staged_bytes=%llu "
                   "world_staged_bytes=%llu native_textures=%zu native_staged_bytes=%llu "
                   "batch_submissions=%zu peak_batch_bytes=%llu staging_capacity=%llu\n",
                   matched_assets, albedos, normals, (unsigned long long)prepared_bytes,
                   (unsigned long long)world_bytes, native_count, (unsigned long long)native_bytes,
                   renderer_->preload_batch_submissions(),
                   (unsigned long long)renderer_->preload_peak_bytes(),
                   (unsigned long long)renderer_->texture_staging_size());
    if (producer_resource_timing_.enabled)
      MW3_LOG(I, "[PRELOAD_PROFILE] prepared_cpu_us=%llu\n",
                   (unsigned long long)(prepared_cpu_nanoseconds / 1000));
  }

  unsigned bind_texture(int handle, bool sharp) {
    // #496: the renderer frees textures when video memory runs out during play.
    // Dropping their receipts makes the next frame that draws one send its
    // pixels again, which upload_pixels() can produce for every live texture. The
    // receipt comes back once they are sent, so later frames don't copy them
    // again; if that upload fails too, the renderer reports the key again.
    sync_freed_texture_receipts();
    auto &entry = textures_.at(handle);
    if (!entry.has_content()) {
      throw std::runtime_error("mw3-re draw references a released texture");
    }
    const auto key = std::uint64_t(handle) * 2 + unsigned(sharp) + 1;
    unsigned &index = sharp ? entry.sharp_index : entry.scene_index;
    if (index != no_binding) {
      if (!scene_.texture_slot_matches(index, key, entry.version, entry.width,
                                      entry.height)) {
        throw std::runtime_error(
            "Producer Scene texture binding mismatch: handle=" +
            std::to_string(handle) + " sharp=" + std::to_string(sharp) +
            " slot=" + std::to_string(index) +
            " textures=" + std::to_string(scene_.textures.size()) +
            " key=" + std::to_string(key) +
            " version=" + std::to_string(entry.version) +
            " extent=" + std::to_string(entry.width) + "x" +
            std::to_string(entry.height));
      }
      return index;
    }
    const auto w = entry.width;
    const auto h = entry.height;
    vk::TextureRef ref{key, entry.version, w, h, vk::TexFormat::rgba8888, {},
                       {}, entry.source, entry.pack16};
    const auto current = submitted_textures_.find(ref.key);
    if (current == submitted_textures_.end() ||
        current->second != std::array<std::uint64_t, 3>{ref.hash, w, h}) {
      // Held readback is already straight RGBA at the output extent. Its
      // nearest SSAA sampling must preserve alpha-zero RGB as well.
      ref.pixels32 = upload_pixels(handle);
      if (receipts_to_restore_.erase(ref.key))
        submitted_textures_[ref.key] = {ref.hash, w, h};
    }
    index = unsigned(scene_.textures.size());
    scene_.textures.push_back(std::move(ref));
    return index;
  }

  static std::vector<uint32_t> rgba_copy(const std::vector<uint32_t> &argb) {
    std::vector<uint32_t> rgba;
    rgba.reserve(argb.size());
    for (const auto pixel : argb) {
      rgba.push_back((pixel & 0xff00ff00U) | ((pixel & 255U) << 16) |
                     ((pixel >> 16) & 255U));
    }
    return rgba;
  }

  void save_capture() {
    std::vector<uint32_t> pixels;
    int width = 0, height = 0;
    if (!read_back(&pixels, &width, &height)) {
      throw std::runtime_error("Core Critical frame capture had no pixels");
    }
    auto *surface = SDL_CreateSurfaceFrom(
        width, height, SDL_PIXELFORMAT_ARGB8888, pixels.data(), width * 4);
    if (!surface) {
      throw std::runtime_error(SDL_GetError());
    }
    const bool saved = SDL_SaveBMP(surface, capture_path_.c_str());
    SDL_DestroySurface(surface);
    if (!saved) {
      throw std::runtime_error(SDL_GetError());
    }
    capture_path_.clear();
  }

  sdlfe::EditorUiSource *editor_source_{};
  const SDL_ThreadID editor_thread_ = SDL_GetCurrentThreadID();
  bool editor_present_active_{};
  SDL_Window *window_;
  std::shared_ptr<cc_mw3_re::platform::SdlWindowStateTracker>
      window_state_tracker_;
  cc_mw3_re::platform::NativeWindowHandle native_window_;
  HWND hwnd_;
  const bool native_wsi_;
  // Changes only when FSR gives way to ordinary anti-aliasing (use_settings_without_upscaler).
  vk::Renderer::Quality quality_;
  mw34::sun::Settings lighting_;
  // Ours (#997): the campaign table's rain for the loaded mission (0 none),
  // how wet the world is, and the game clock it was last advanced to.
  float campaign_rain_intensity_ = 0.0f;
  float world_wetness_ = 0.0f;
  float world_puddles_ = 0.0f;
  // The lightning's light: flash, azimuth, elevation (world_lightning).
  std::array<float, 3> lightning_{};
  // The main view's camera for the wet screen pass (world_rain_camera).
  std::array<float, 12> wet_camera_{};
  bool wet_camera_valid_ = false;
  // Ours (#1148): pending GPU canopy droplet update attached once to the next
  // non-HUD, non-canvas scene packet.
  mw34::world_rain::CanopySceneUpdate pending_canopy_update_{};
  bool canopy_reset_pending_ = true;
  float rain_clock_ = 0.0f;
  bool rain_clock_valid_ = false;
  bool display_hdr_ = false;
  const mw34::sun::Settings base_lighting_;
  const bool campaign_enabled_;
  const sdlfe::DisplayMode display_mode_;
  const bool sun_explicit_;
  const mw34::sun::TestOverride sun_test_;
  const bool hemisphere_requested_;
  const float hemisphere_sky_gain_, hemisphere_ground_gain_;
  // Producer-owned handles and areas; texels are borrowed only at frame freeze.
  mw34::sun::TerrainAlbedo terrain_albedo_;
  std::string hemisphere_lighting_id_;
  bool hemisphere_measuring_{}, hemisphere_logged_{}, hemisphere_scene_submitted_{};
  bool lab_preview_lighting_{};
  std::shared_ptr<const ::platform::prepared::EnvironmentSelection>
      environment_;
  std::unique_ptr<mw34::materials::StreamedHeightCache> streamed_height_cache_;
  std::optional<std::tuple<std::uint64_t, std::uint32_t, int32_t, int32_t>> streamed_height_cell_;
  std::vector<std::size_t> streamed_height_deferred_;
  std::uint64_t streamed_height_sample_{};
  const bool scenery_placeholder_enabled_ = [] {
    const auto *value = SDL_getenv("MW34_SCENERY_PLACEHOLDER");
    return value && std::string_view(value) == "1";
  }();
  std::set<std::uint32_t> scenery_drawn_;
  std::shared_ptr<const zcls::ZbdObservationSession> observation_session_;
  // Owned current-mission state: canonical mission ID plus resolved campaign
  // lighting/policy. The profile pointer refers only to the static campaign
  // profile database (no borrowed native pointers).
  ::platform::MissionIdentity current_mission_identity_{};
  std::string current_mission_id_;
  std::string mission_region_, region_mission_id_; // See mission_region().
  std::uint64_t mission_region_generation_{};      // Counts changes of mission_region().
  bool mission_world_loaded_{};
  mw34::campaign::ResolvedMissionLighting current_mission_lighting_{};
  mw34::flare::LampSlots flare_slots_;
  std::optional<double> flare_last_time_;
  struct FlareView {
    ::platform::ProducerView view;
    int32_t first, end;
  };
  std::optional<FlareView> pending_flare_view_;
  bool sun_glare_{}, sun_visible_last_frame_{}, flare_world_drawn_{};
  bool gameplay_frame_{};
  // Validate the original request before sanitizing or loading prepared models. Changes only
  // together with quality_.
  RendererBridgeConfig bridge_config_;
  // What to start with when the player's upscaler cannot run on this computer.
  struct WithoutUpscaler {
    vk::Renderer::Quality quality;
    RendererBridgeConfig bridge_config;
  };
  std::optional<WithoutUpscaler> without_upscaler_;
  sdlfe::benchmark::Run* benchmark_run_{};
  std::optional<CameraHistoryEnableScope> camera_history_scope_;
  std::optional<double> benchmark_time_;
  sdlfe::benchmark::EffectCounts benchmark_effects_;
  uint64_t benchmark_swapchain_{};
  PreparedModels prepared_;
  const cc::geometry::Mode geometry_mode_;
  const bool geometry_debug_;
  const cc::geometry::TerrainDetail terrain_detail_;
  // How many stock terrain models drew the refined mesh, for the shutdown log.
  mutable uint64_t terrain_detail_models_{};
  cc::geometry::Statistics geometry_statistics_;
  std::size_t screen_2d_capacity_{cc::geometry::kMaxScreen2DPrimitivesPerScene};
  bool screen_2d_pipeline_unavailable_for_test_{false};
  struct NativeGeometry {
    std::weak_ptr<const cc::geometry::Resource> source;
    std::shared_ptr<const vk::ModelGeometry> geometry;
  };
  std::map<std::uint64_t, NativeGeometry> native_geometry_;
  std::uint64_t native_geometry_prune_passes_{};
  // The key prune_native_geometry_slice() continues from at the next scene.
  std::uint64_t native_geometry_prune_cursor_{};
  // #521: once-per-session report state shared by every Renderer this frame
  // renderer builds; declared before renderer_ so it outlives each of them.
  sdlfe::HealthSession health_session_;
  // Totals the health line keeps across scene resets, which replace these sources.
  std::uint64_t retired_page_loads_{};
  bool test_switches_requested_{}, test_switches_applied_{};
#ifndef MW3_PACKAGE_BUILD
  const std::uint64_t dev_zoom_cap_bytes_{parse_dev_zoom_cap_bytes()};
  const bool dev_zoom_stats_enabled_{parse_dev_zoom_stats_enabled()};
#endif
  vk::Renderer::VideoMemoryPressure retired_memory_pressure_{};
  std::unique_ptr<vk::Renderer> renderer_;
  // Declared after renderer_: join before destroying the backend, including
  // unwinding. Only the producer accesses textures and builds the next scene.
  std::unique_ptr<RenderWorker> worker_;
  // Submission number of the last queued resident present (0 = none), so the producer keeps at
  // most one presented frame in flight.
  std::size_t last_present_job_ = 0;
  bool strict_wait_timed_out_ = false;
  std::mutex recycle_mutex_;
  std::vector<vk::Scene> recycled_scenes_;
  std::uint64_t scene_storage_adoptions_{}; // read by scene_binding_statistics()
  // Draws in the largest scene so far in this mission.
  std::size_t most_scene_draws_ = 0;
  TextureReceipts submitted_textures_;
  // Receipts cleared with dropped work, until the next mission start checks which
  // of their textures the card still holds (keep_receipts_of_textures_on_card).
  TextureReceipts cleared_receipts_;
  // Receipts dropped because the renderer freed the texture (#496), restored
  // once its pixels have been sent again.
  std::set<std::uint64_t> receipts_to_restore_;
  const sdlfe::FrameShape *shape_{};
  vk::Scene scene_{};
  ::platform::ProducerView producer_view_{};
  bool main_camera_pass_{};
  std::optional<::platform::ProducerProjection> main_projection_; // of this frame's main view
  std::uint64_t producer_reset_generation_{1}, producer_packet_id_{};
  bool producer_failed_{}, producer_generation_exhausted_{};
  testing::ProducerViewObserver* producer_observer_{};
  std::array<int, 4> viewport_{0, 0, 640, 480};
  std::array<float, 3> fog_{};
  std::shared_ptr<SortedTextureMemory> sorted_texture_memory_ = std::make_shared<SortedTextureMemory>();
  std::vector<Texture> textures_;
  std::vector<uint32_t> held_;
  std::string capture_path_;
  std::uint64_t texture_version_{}, retired_draws_{}, retired_presents_{};
  std::uint64_t retired_soft_depth_copies_{}; // soft sprite edges (#892)
  std::atomic<std::uint64_t> presented_frames_{}, resident_draws_{};
  std::uint64_t retired_geometry_buffers_{};
  QualityStatistics retired_quality_{};
  std::map<const ::platform::prepared::Image *, int32_t> prepared_textures_;
  std::map<const ::platform::prepared::Image *,
           std::weak_ptr<const ::platform::prepared::Textures>> prepared_skin_owners_;
  std::map<const ::platform::prepared::NormalImage *,
           std::weak_ptr<const ::platform::prepared::Textures>> prepared_skin_normal_owners_;
  // Stale alternate skin slots, released by retire_skin_textures at the next scene boundary.
  std::vector<int32_t> retiring_skin_textures_;
  std::map<const ::platform::prepared::NormalImage *, int32_t>
      prepared_normals_;
  std::map<const ::platform::prepared::Batch *,
           std::shared_ptr<const vk::ModelGeometry>>
      prepared_geometry_;
  mw34::skinning::History prepared_bone_history_;
  std::uint64_t group_load_epoch_{1};
  std::map<int, int32_t> surface_normal_textures_;
  testing::PreloadTestState preload_test_state_;
  bool prepared_preload_pending_{true};
  bool first_world_preload_pending_{false};
  bool mission_targets_refused_{false};
  bool mission_targets_unusable_{false};
  bool mission_targets_admitted_{false};
  std::uint64_t device_generation_{0};
  std::uint64_t mission_targets_device_generation_{0};
  uint32_t mission_target_width_{0}, mission_target_height_{0};
  uint32_t committed_mission_target_width_{0}, committed_mission_target_height_{0};
  // Texture memory lines printed after mission preloads; never reset (#518 checks).
  std::size_t texture_memory_log_count_{};
  bool logged_first_normal_trace_{false};
  // Names survive handle reuse/reloads; unknown names use the upload handle.
  std::uint64_t deferred_material_admissions_{};
  std::uint64_t prepared_batches_{}, retired_model_draws_{},
      cpu_clipped_triangles_{}, named_textures_{};
  bool suppress_model_draws_{};
  cc::geometry::CpuReason last_model_submission_refusal_{
      cc::geometry::CpuReason::backend_refusal};
  cc::geometry::CpuCensus cpu_census_;
  std::array<std::array<std::uint32_t, 3>, cc::geometry::kCpuReasonCount> cpu_static_names_{};
  std::uint64_t retired_model_uploads_{};
  std::uint64_t retired_lit_draws_{}, retired_normal_draws_{};
  unsigned texture_limit_{}, resident_width_{}, resident_height_{};
  bool resident_frontend_{false}, resident_mission_targets_{false};
  bool frontend_canvas_scope_{false};
  mw34::temporal::DrawnFrame drawn_camera_frame_;
  bool temporal_frame_since_present_{};
  // A failed completion on the render thread, until the game thread reports it.
  std::mutex drawn_frame_failure_mutex_;
  std::exception_ptr drawn_frame_failure_;
  struct FailedResizeExtent {
    unsigned width{0};
    unsigned height{0};
    bool frontend{false};
    bool require_mission{false};
    std::uint64_t device_generation{0};
    bool active{false};
  } failed_resize_extent_{};
  int held_width_{}, held_height_{};
  int32_t present_window_width_{}, present_window_height_{};
  bool window_bound_{}, presented_{}, reported_resident_{}, reset_pending_{};
  bool window_was_hidden_{};
  const bool cpu_profile_ = cpu_profile_requested();
  mw34::timing::ProducerResourceTiming producer_resource_timing_{};
  std::uint64_t render_ticks_{}, transport_ticks_{};
  std::uint64_t detail_frame_{};
  sdlfe::PhotoDetailTime photo_detail_time_;  // Ours (#781): renderer-owned hold/rebase
  bool png_readback_{};  // Ours (#781): producer-only capture exception policy
  std::uint64_t worker_render_ticks_{}, worker_present_ticks_{};
  std::uint64_t gpu_sharp_draws_{}, render_calls_{};
  std::uint64_t prepared_emit_ticks_{}, append_ticks_{};
  PreparedDrawCpuStatistics prepared_cpu_;
  std::uint64_t gpu_prepared_vertices_{}, prepared_reference_vertices_{},
      early_prepared_models_{}, prepared_cpu_fallback_batches_{};
  const bool prepared_cache_enabled_;
  const std::size_t local_staging_budget_;
  PreparedDrawCache prepared_draw_cache_;
  std::optional<ThorShotObserver> thor_shot_observer_;
};

} // namespace

RendererBridgeConfig configure_bridge(sdlfe::RendererBackend backend,
                                      const sdlfe::CoreCriticalQuality &requested_quality,
                                      const sdlfe::CoreCriticalAssets &assets) {
  const auto quality = quality_with_upscaler(requested_quality, assets);
  const bool pom_requested = assets.pom || assets.pom_quality != 0U;
  if (pom_requested &&
      (backend != sdlfe::RendererBackend::core_critical_dxgi &&
       backend != sdlfe::RendererBackend::core_critical_wsi))
    throw std::runtime_error(
        "--cc-pom 1 requires a Core Critical Vulkan backend");
  if (pom_requested && assets.lighting != "normal")
    throw std::runtime_error("--cc-pom 1 requires --cc-lighting normal");
  const bool water_detail_requested =
      assets.water_detail_explicit && assets.water_detail;
  const bool cloud_detail_requested =
      assets.cloud_detail_explicit && assets.cloud_detail;
  if ((water_detail_requested || cloud_detail_requested) &&
      assets.lighting != "normal") {
    std::string flags;
    if (water_detail_requested)
      flags = "--cc-water-detail 1";
    if (cloud_detail_requested) {
      if (!flags.empty())
        flags += " and ";
      flags += "--cc-cloud-detail 1";
    }
    throw std::runtime_error("Surface detail (" + flags +
                             ") requires --cc-lighting normal");
  }
  auto config = RendererBridgeConfig::from_diagnostic_env(
      !assets.dynamic_lighting_explicit, !assets.sun_shadows_explicit);
  // #521: a report made with a test switch says so.
  if (config.test_vram_budget_mb)
    MW3_LOG(I, "mw3: test switch MW3_TEST_VRAM_BUDGET_MB=%u\n", config.test_vram_budget_mb);
  if (config.test_fail_alloc)
    MW3_LOG(I, "mw3: test switch MW3_TEST_FAIL_ALLOC=%u\n", config.test_fail_alloc);
  if (config.test_device_lost)
    MW3_LOG(I, "mw3: test switch MW3_TEST_DEVICE_LOST=1\n");
  config.environment_packs_explicit = assets.environment_packs_explicit;
  if (assets.environment_packs_explicit) {
    // The launcher's selected environment packs own normal-map inputs. Stale
    // development paths must not add catalogs outside that selection.
    config.surface_normal_catalog.clear();
    config.world_normal_manifest.clear();
  }
  if (assets.sun_shadows_explicit)
    config.sun_shadows = assets.sun_shadows;
  if (assets.dynamic_lighting_explicit) {
    // The launcher's explicit choice owns this run, including the diagnostic
    // environment fallback, so stale development variables cannot re-enable it.
    config.effect_lights = false;
    config.effect_light_catalog.clear();
    config.fixture_lights = false;
    config.mech_headlights = false;
    config.stock_headlights.clear();
    config.headlight_bindings.clear();
  }
  const bool dynamic_lighting_allowed =
      !assets.dynamic_lighting_explicit || assets.dynamic_lighting;
  if (assets.effect_lights && dynamic_lighting_allowed) {
    config.effect_lights = true;
    config.effect_light_catalog = assets.effect_light_catalog;
  }
  if (assets.dynamic_lighting_explicit)
    config.fixture_lights = assets.fixture_lights && dynamic_lighting_allowed;
  else if (assets.fixture_lights)
    config.fixture_lights = true;
  if (assets.mech_headlights && dynamic_lighting_allowed) {
    config.mech_headlights = true;
    config.stock_headlights = assets.stock_headlights;
    config.headlight_bindings = assets.headlight_bindings;
  }
  config.parallax_materials = pom_requested;
  config.parallax_quality =
      pom_requested ? (assets.pom_quality ? assets.pom_quality : 2U) : 0U;
  // These explicit launch options own surface detail for this session. They
  // are not inferred from development environment variables.
  config.water_detail = assets.water_detail_explicit && assets.water_detail;
  config.cloud_detail = assets.cloud_detail_explicit && assets.cloud_detail;
  // An older launcher passes no flag: the exhaust stays on, as its setting's default.
  config.missile_exhaust = !assets.missile_exhaust_explicit || assets.missile_exhaust;
  config.enhanced_explosions_catalog = assets.enhanced_explosions_catalog;
  config.blast_sheets = assets.blast_sheets;
  config.night_visibility_gain = mw34::night_visibility::shadow_gain(assets.night_visibility);
  config.daytime_lighting = assets.daytime_lighting;
  config.world_rain = assets.world_rain_explicit && assets.world_rain;
  config.canopy_drops = config.world_rain && assets.canopy_drops;
  if (assets.environment) {
    MW3_LOG(I,
                 "Environment renderer catalogs: %zu authored, %zu world\n",
                 assets.environment->authored_manifests.size(),
                 assets.environment->world_manifests.size());
    config.environment_authored_manifests =
        assets.environment->authored_manifests;
    config.environment_world_manifests = assets.environment->world_manifests;
  }
  config.dxgi_present = (backend != sdlfe::RendererBackend::core_critical_wsi);
  config.window_mode = "windowed";
  // The development option is the only source; 100 keeps the original allocation
  // and rendering path.
  config.world_scale_percent = assets.world_scale_percent;
  config.remaster_width = 0;
  config.remaster_height = 0;
  config.vsync = assets.vsync;
  // A scored benchmark needs v-sync off whatever the player chose. The line
  // above stays verbatim: stage_mw3_re_runtime.py detects the vsync capability
  // from it.
  if (assets.benchmark_run) config.vsync = false;
  // A benchmark compares the presented pixels and must not pay for the monitor.
  config.performance_monitor = assets.performance_monitor && !assets.benchmark_run;
  config.require_immediate_present = assets.benchmark_run != nullptr;
  config.strict_swapchain_readback = assets.benchmark_run && assets.benchmark_run->strict();
#ifndef MW3_PACKAGE_BUILD
  const std::uint64_t dev_zoom_cap_bytes = parse_dev_zoom_cap_bytes();
  const bool dev_zoom_stats_enabled = parse_dev_zoom_stats_enabled();
  if (assets.benchmark_run && (dev_zoom_cap_bytes || dev_zoom_stats_enabled))
    throw std::runtime_error("Benchmark does not allow active renderer diagnostics");
#endif
  if (assets.benchmark_run && (config.cpu_profile || config.gpu_profile ||
                              config.vk_validation || config.detail_fixed_time ||
                              config.buffer_growth_trace || config.trace_native_bindings))
    throw std::runtime_error("Benchmark does not allow active renderer diagnostics");
  if (assets.benchmark_run && config.world_scale_percent != 100)
    throw std::runtime_error("Benchmark requires --cc-world-scale 100");
#ifdef MW3_PACKAGE_BUILD
  config.temporal_inputs = false;
  config.temporal_jitter = false;
  config.fsr = false;
  config.temporal_dump_frames.clear();
  config.temporal_dump_dir.clear();
#else
  if (assets.benchmark_run) {
    config.temporal_inputs = false;
    config.temporal_jitter = false;
    config.fsr = false;
    config.temporal_dump_frames.clear();
    config.temporal_dump_dir.clear();
  }
#endif
  configure_upscaler(config, assets);
  config.gpu_models = (assets.geometry != "legacy");
  config.geometry = assets.geometry;
  config.render_thread = assets.render_thread;
  config.geometry_debug_normals = assets.geometry_debug_normals;

  // Quality
  if (!zcls::is_supported_view_distance(quality.draw_distance))
    throw std::runtime_error(
        "--cc-draw-distance supports only 800, 1200, 1600, 2400 or 3200");
  config.draw_distance = quality.draw_distance;
  config.antialiasing = quality.antialiasing;
  config.anisotropy = quality.anisotropy;
  if (quality.antialiasing == "fxaa") {
    config.fxaa = true;
    config.samples_x = 1;
    config.samples_y = 1;
  } else if (quality.antialiasing == "ssaa2") {
    config.fxaa = false;
    config.samples_x = 2;
    config.samples_y = 1;
  } else if (quality.antialiasing == "ssaa4") {
    config.fxaa = false;
    config.samples_x = 2;
    config.samples_y = 2;
  } else if (quality.antialiasing != "off") {
    throw std::runtime_error("--cc-aa supports off, fxaa, ssaa2 or ssaa4");
  }
  if (config.world_scale_percent < 100 &&
      (config.samples_x != 1 || config.samples_y != 1))
    throw std::runtime_error(
        "--cc-world-scale below 100 requires AA off or FXAA, not SSAA");
  if (quality.anisotropy != "1" && quality.anisotropy != "2" &&
      quality.anisotropy != "4" && quality.anisotropy != "8" &&
      quality.anisotropy != "16") {
    throw std::runtime_error("--cc-af supports 1, 2, 4, 8 or 16");
  }
  config.af_level = unsigned(std::stoi(quality.anisotropy));

  // Lighting
  config.lighting = assets.lighting;
  if (assets.lighting != "off" && assets.lighting != "flat" &&
      assets.lighting != "normal")
    throw std::runtime_error("--cc-lighting supports off, flat or normal");
  auto number = [](const std::string &text, float low, float high) {
    char *end = nullptr;
    const float value = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || *end || !std::isfinite(value) || value < low ||
        value > high)
      throw std::runtime_error(
          "Invalid --cc-sun angle (azimuth -360..360, elevation 1..89)");
    return value;
  };
  config.sun_azimuth = number(assets.sun_azimuth, -360.0f, 360.0f);
  config.sun_elevation = number(assets.sun_elevation, 1.0f, 89.0f);
  (void)parse_sun_test(assets);
  config.sun = assets.lighting != "off" || assets.geometry != "legacy";
  config.sun_normals = (assets.lighting == "normal");
  config.normal_maps_enabled = (assets.lighting == "normal");

  if (assets.lighting == "off" && config.sun_shadows) {
    MW3_LOG(I,
                 "Sun shadows requested without sun lighting; sun shadows are disabled\n");
    config.sun_shadows = false;
  }

  if (!config.sun &&
      (config.effect_lights || config.fixture_lights || config.mech_headlights)) {
    MW3_LOG(I,
                 "Dynamic lights requested without sun lighting; effect, "
                 "fixture, and mech headlights are disabled\n");
    config.effect_lights = false;
    config.effect_light_catalog.clear();
    config.fixture_lights = false;
    config.mech_headlights = false;
    config.stock_headlights.clear();
    config.headlight_bindings.clear();
  }

  // An explicit toggle owns the session; otherwise use the resolved local lights,
  // including diagnostic defaults and the lighting prerequisite above.
  const bool dynamic_lighting = assets.dynamic_lighting_explicit
      ? assets.dynamic_lighting
      : config.effect_lights || config.fixture_lights || config.mech_headlights;
  config.lens_flare = assets.lens_flare_explicit ? assets.lens_flare : dynamic_lighting;
  MW3_LOG(I, "[LENS_FLARE] enabled=%d source=%s\n", int(config.lens_flare),
          assets.lens_flare_explicit ? "development override" : "dynamic lighting");

  // Other defaults
  config.fixture_shadows = false;
  config.fixture_atlas_reuse = true;
  config.fixture_atlas_tracked = false;
  config.fixture_atlas_audit = false;
  config.shadow_batch = false;

  return config;
}

std::unique_ptr<VulkanFrameRenderer>
make_renderer(SDL_Window *window, sdlfe::RendererBackend backend,
              const sdlfe::CoreCriticalQuality &quality,
              const sdlfe::CoreCriticalAssets &assets) {
  return std::make_unique<FrameRenderer>(window, backend, quality, assets);
}

namespace testing {
bool observe_producer_views(VulkanFrameRenderer& renderer, ProducerViewObserver* observer) {
    return renderer.observe_producer_views(observer);
}
std::unique_ptr<VulkanFrameRenderer> make_renderer_with_staging_budget(
    SDL_Window *window, sdlfe::RendererBackend backend, const sdlfe::CoreCriticalQuality &quality,
    const sdlfe::CoreCriticalAssets &assets, std::size_t local_staging_budget) {
    return std::make_unique<FrameRenderer>(window, backend, quality, assets, local_staging_budget);
}

testing::PacketByteBreakdown testing::packet_byte_breakdown(const mw34::vkscene::Scene &scene) {
    return FrameRenderer::packet_byte_breakdown_for_test(scene);
}
testing::StagingTestState testing::staging_state(VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->staging_state_for_test();
}

void testing::set_decal_picture_reader(VulkanFrameRenderer &renderer, DecalPictureReader reader) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_decal_picture_reader_for_test(std::move(reader));
}
void testing::set_skin_cache_budget(VulkanFrameRenderer &renderer, std::size_t bytes) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_skin_cache_budget_for_test(bytes);
}

void testing::emit_prepared_batch_for_test(VulkanFrameRenderer &renderer,
                                           const PreparedBatchDraw &draw,
                                           const ::platform::ModelDrawContext &context) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->emit_prepared_batch_for_test(draw, context);
}

void testing::emit_prepared_for_test(VulkanFrameRenderer &renderer,
                                     const PreparedBatchDraw &draw,
                                     const ::platform::ModelDrawContext &context,
                                     std::size_t batch_count) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->emit_prepared_for_test(draw, context, batch_count);
}

testing::NativeAlphaTestState testing::native_alpha_state_for_test(VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->native_alpha_state_for_test();
}

void testing::warm_scene_pipelines_for_test(VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->warm_scene_pipelines_for_test();
}

void testing::set_native_alpha_storage_limit_for_test(VulkanFrameRenderer &renderer, std::size_t bytes) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_native_alpha_storage_limit_for_test(bytes);
}

void testing::set_native_hypot_contract_for_test(VulkanFrameRenderer &renderer, std::optional<bool> qualified) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_native_hypot_contract_for_test(qualified);
}

void testing::set_screen_2d_capacity_for_test(VulkanFrameRenderer &renderer,
                                              std::size_t max_records) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_screen_2d_capacity_for_test(max_records);
}

void testing::set_screen_2d_pipeline_unavailable_for_test(VulkanFrameRenderer &renderer,
                                                          bool unavailable) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_screen_2d_pipeline_unavailable_for_test(unavailable);
}

void testing::set_screen_2d_rounding_unsupported_for_test(VulkanFrameRenderer &renderer,
                                                        bool independence) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    typed->set_screen_2d_rounding_unsupported_for_test(independence);
}

std::size_t testing::pending_skin_retirements(VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->pending_skin_retirements_for_test();
}

std::array<float, 6> testing::last_model_projection(VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->last_model_projection_for_test();
}

bool testing::display_lighting_is_stock(VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->display_lighting_is_stock_for_test();
}

std::optional<std::array<float, 3>> testing::displayed_ground_albedo(
    VulkanFrameRenderer &renderer) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->displayed_ground_albedo_for_test();
}

testing::NamedTextureTestState testing::named_texture_state(
    VulkanFrameRenderer &renderer, int32_t handle) {
    auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
    if (!typed)
        throw std::runtime_error("Renderer is not a FrameRenderer");
    return typed->named_texture_state_for_test(handle);
}

static FrameRenderer &preload_impl(VulkanFrameRenderer &renderer) {
  auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
  if (!typed)
    throw std::runtime_error("Renderer is not a FrameRenderer");
  return *typed;
}
void set_preload_fault_injection(VulkanFrameRenderer &renderer, const vk::PreloadFaultInjection &fault) {
  preload_impl(renderer).set_preload_fault_for_test(fault);
}
void set_preload_batch_cap(VulkanFrameRenderer &renderer, std::uint64_t bytes) {
  preload_impl(renderer).set_preload_batch_cap_for_test(bytes);
}
void set_preload_memory_block_cap(VulkanFrameRenderer &renderer, std::uint64_t bytes) {
  preload_impl(renderer).set_preload_memory_block_cap_for_test(bytes);
}
PreloadTestState preload_test_state(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).preload_state_for_test();
}
bool has_texture_receipt(VulkanFrameRenderer &renderer, int32_t handle, bool sharp) {
  return preload_impl(renderer).texture_receipt_for_test(handle, sharp);
}
UpscalerTestState upscaler_state(VulkanFrameRenderer &renderer) {
  auto &backend = preload_impl(renderer).backend_for_test();
  const auto &config = backend.bridge_config_for_test();
  const auto quality = backend.quality_for_test();
  return {config.fsr, config.temporal_inputs, quality.fxaa, quality.samples_x,
          config.world_scale_percent, backend.fsr_version_for_test(), backend.upscaler_failed(),
          backend.reduced_world_active_for_test(), backend.fsr_totals_for_test()[0]};
}
bool scene_overlap(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().scene_overlap();
}
bool is_texture_gpu_resident(VulkanFrameRenderer &renderer, int32_t handle, bool sharp) {
  return preload_impl(renderer).backend_for_test().texture_resident(std::uint64_t(handle) * 2 + unsigned(sharp) + 1);
}
std::size_t texture_memory_log_count(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).texture_memory_log_count_for_test();
}
mw34::texture_staging::Pack16 texture_format(VulkanFrameRenderer &renderer, int32_t handle,
                                             bool sharp) {
  return preload_impl(renderer).backend_for_test().texture_format_for_test(
      std::uint64_t(handle) * 2 + unsigned(sharp) + 1);
}
vk::TextureSource texture_source(VulkanFrameRenderer &renderer, int32_t handle, bool sharp) {
  return preload_impl(renderer).backend_for_test().texture_source_for_test(
      std::uint64_t(handle) * 2 + unsigned(sharp) + 1);
}
bool has_partial_texture_cache_entry(VulkanFrameRenderer &renderer, int32_t handle, bool sharp) {
  return preload_impl(renderer).backend_for_test().partial_texture(std::uint64_t(handle) * 2 + unsigned(sharp) + 1);
}
bool is_model_geometry_gpu_uploaded(VulkanFrameRenderer &renderer, std::uint64_t key) {
  return preload_impl(renderer).backend_for_test().model_uploaded(key);
}
bool has_partial_model_buffer_entry(VulkanFrameRenderer &renderer, std::uint64_t key) {
  return preload_impl(renderer).backend_for_test().partial_model(key);
}
std::size_t video_memory_full_log_count(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().video_memory_full_log_count();
}
std::size_t memory_table_log_count(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().health_session().memory_table_log_count.load();
}
std::size_t memory_report_heaps_within_size(VulkanFrameRenderer &renderer, std::size_t &heaps) {
  const auto report = preload_impl(renderer).backend_for_test().memory_report();
  heaps = report.size();
  std::size_t within = 0;
  for (const auto &heap : report)
    within += heap.used_bytes <= heap.size_bytes;
  return within;
}
const void *health_session_of(VulkanFrameRenderer &renderer) {
  return &preload_impl(renderer).backend_for_test().health_session();
}
bool renderer_header_printed(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().health_session().renderer_header_printed.load();
}
bool is_device_fault_owner(VulkanFrameRenderer &renderer) {
  return vk::Renderer::device_fault_owner_for_test() == &preload_impl(renderer).backend_for_test();
}
bool device_fault_enabled(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().device_fault_enabled_for_test();
}
bool any_device_fault_owner() { return vk::Renderer::device_fault_owner_for_test() != nullptr; }
std::uint64_t scene_render_frame(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().render_frame();
}
std::size_t frame_skin_palette_bones(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().frame_skin_bones();
}
void free_unused_model_buffers(VulkanFrameRenderer &renderer, std::uint64_t min_age_frames) {
  preload_impl(renderer).backend_for_test().free_unused_model_buffers_for_test(min_age_frames);
}
void free_unused_textures(VulkanFrameRenderer &renderer, std::uint64_t min_age_frames) {
  preload_impl(renderer).backend_for_test().free_unused_textures_for_test(min_age_frames);
}
bool texture_awaiting_pixels(VulkanFrameRenderer &renderer, int32_t handle, bool sharp) {
  return preload_impl(renderer).backend_for_test().texture_awaiting_pixels(
      std::uint64_t(handle) * 2 + unsigned(sharp) + 1);
}
std::uint64_t shared_texture_staging_size(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().texture_staging_size();
}
bool shared_texture_staging_mapped(VulkanFrameRenderer &renderer) {
  return preload_impl(renderer).backend_for_test().texture_staging_mapped();
}
MissionTargetTestState mission_target_test_state(VulkanFrameRenderer &renderer) {
  auto &backend = preload_impl(renderer).backend_for_test();
  return {backend.frontend_canvas(),
          backend.has_usable_targets(),
          backend.has_usable_mission_targets(),
          backend.has_prepared_mission_targets(),
          backend.raster_width(),
          backend.raster_height(),
          backend.target_generation(),
          backend.zoom_vram_stats().target_allocations};
}
void set_mission_targets_unusable_for_test(VulkanFrameRenderer &renderer, bool unusable) {
  preload_impl(renderer).set_mission_targets_unusable_for_test(unusable);
}
void reset_drawn_camera_history_with_null_backend_for_test(VulkanFrameRenderer &renderer) {
  preload_impl(renderer).reset_drawn_camera_history_with_null_backend_for_test();
}
CanopyGpuTestState canopy_gpu_test_state(VulkanFrameRenderer &renderer) {
  auto &backend = preload_impl(renderer).backend_for_test();
  const auto probe = backend.probe_canopy_for_test();
  return {probe.compute_dispatches,
          backend.uploads,
          probe.drop_count,
          probe.field_width,
          probe.field_height,
          probe.render_width,
          probe.render_height,
          probe.bead_texels,
          probe.film_texels,
          probe.film_sum,
          probe.device_local};
}
TemporalInputsTestReadback temporal_inputs_readback(VulkanFrameRenderer &renderer) {
  auto &backend = preload_impl(renderer).backend_for_test();
  auto rb = backend.temporal_inputs_readback_for_test();
  return {rb.width,
          rb.height,
          rb.allocated,
          rb.allocation_count,
          static_cast<std::uint32_t>(rb.depth_layout),
          static_cast<std::uint32_t>(rb.motion_layout),
          static_cast<std::uint32_t>(rb.validity_layout),
          std::move(rb.depth),
          std::move(rb.motion),
          std::move(rb.validity),
          std::move(rb.reactive),
          std::move(rb.fsr_motion),
          std::move(rb.fsr_reactive),
          std::move(rb.fallback_reason),
          rb.reset_required};
}

struct RigidCaptureTestAccess {
    static FrameRenderer &impl(VulkanFrameRenderer &renderer) {
        auto *typed = dynamic_cast<FrameRenderer *>(&renderer);
        if (!typed)
            throw std::runtime_error("Renderer is not a FrameRenderer");
        return *typed;
    }
    static std::shared_ptr<const CapturedNativeRigid> capture(
        VulkanFrameRenderer &renderer, const zcls::Node &node,
        const ::platform::ModelDrawContext &context,
        const zmod::RigidGeometryEligibility &eligibility, std::size_t maximum_owned_bytes) {
        return impl(renderer).capture_original_rigid(
            node, context, eligibility, maximum_owned_bytes);
    }
    static bool validate(VulkanFrameRenderer &renderer, const CapturedNativeRigid &captured) {
        return impl(renderer).validate_captured_original_rigid(captured);
    }
    static std::vector<NativeGroundRangeAdmission> baseline_admissions(
        VulkanFrameRenderer &renderer,
        const std::shared_ptr<const cc::geometry::Resource> &resource,
        const ::platform::ModelDrawContext &context,
        const std::vector<cc::geometry::Material> &materials) {
        return impl(renderer).native_geometry_admissions(resource, context, materials);
    }
    static std::shared_ptr<mw34::materials::SurfaceDecodedBudget> surface_budget(
        VulkanFrameRenderer &renderer) {
        return impl(renderer).prepared_.surface_budget();
    }
    static void set_mission_and_environment(
        VulkanFrameRenderer &renderer, std::string mission_id,
        std::shared_ptr<const ::platform::prepared::EnvironmentSelection> environment) {
        auto &r = impl(renderer);
        r.current_mission_id_ = std::move(mission_id);
        r.environment_ = std::move(environment);
    }
    static void seed_authored_normal(VulkanFrameRenderer &renderer,
                                     const mw34::materials::SurfaceKey &key,
                                     mw34::materials::WorldNormalCache::TextureRecord record) {
        auto &r = impl(renderer);
        r.surface_normals_.loaded = true;
        const int idx = int(r.surface_normals_.cache.textures.size());
        r.surface_normals_.cache.textures.push_back(std::move(record));
        r.surface_normals_.cache.register_authored(key, idx);
        r.forget_surface_answers();
    }
    static void seed_authored_no_normal(VulkanFrameRenderer &renderer,
                                        const mw34::materials::SurfaceKey &key) {
        auto &r = impl(renderer);
        r.surface_normals_.loaded = true;
        r.surface_normals_.cache.register_authored(key, -1);
        r.forget_surface_answers();
    }
    static void mutate_normal_record(VulkanFrameRenderer &renderer, int index,
                                     std::uint32_t width, std::uint32_t height,
                                     std::uint64_t hash,
                                     std::vector<std::uint32_t> pixels) {
        auto &rec = impl(renderer).surface_normals_.cache.textures.at(std::size_t(index));
        rec.width = width;
        rec.height = height;
        rec.hash = hash;
        rec.pixels32 = std::move(pixels);
    }
    static void advance_group_epoch(VulkanFrameRenderer &renderer) {
        ++impl(renderer).group_load_epoch_;
    }
    static std::uint64_t group_epoch(const VulkanFrameRenderer &renderer) {
        return impl(const_cast<VulkanFrameRenderer &>(renderer)).group_load_epoch_;
    }
    static void set_slot_surface_key(VulkanFrameRenderer &renderer, int handle,
                                     const mw34::materials::SurfaceKey &key) {
        auto &slot = impl(renderer).textures_.at(std::size_t(handle));
        slot.sorted_model_pixels.reset();
        slot.surface_key = key;
    }
    static void set_slot_version(VulkanFrameRenderer &renderer, int handle,
                                 std::uint64_t version) {
        auto &slot = impl(renderer).textures_.at(std::size_t(handle));
        slot.sorted_model_pixels.reset();
        slot.version = version;
    }
    static void set_slot_group_epoch(VulkanFrameRenderer &renderer, int handle,
                                     std::uint64_t epoch) {
        auto &slot = impl(renderer).textures_.at(std::size_t(handle));
        slot.sorted_model_pixels.reset();
        slot.group_load_epoch = epoch;
    }
    static std::array<bool, 2> texture_cache_state(VulkanFrameRenderer &renderer, int handle) {
        const auto &slot = impl(renderer).textures_.at(std::size_t(handle));
        return {bool(slot.sorted_model_pixels), slot.surface_answers.normal_known};
    }
    static void set_slot_pixels(VulkanFrameRenderer &renderer, int handle,
                                unsigned width, unsigned height,
                                std::vector<std::uint32_t> pixels) {
        auto &slot = impl(renderer).textures_.at(std::size_t(handle));
        slot.sorted_model_pixels.reset();
        slot.prepared_image = nullptr;
        slot.prepared_normal = nullptr;
        slot.world_normal = -1;
        slot.world_normal_reloaded = false;
        slot.width = width;
        slot.height = height;
        slot.pixels.store(std::move(pixels), mw34::texture_staging::Pack16::none);
    }
};

std::shared_ptr<const CapturedNativeRigid> RigidCaptureTestHook::capture_original_rigid(
    VulkanFrameRenderer &renderer, const zcls::Node &node,
    const ::platform::ModelDrawContext &context, const zmod::RigidGeometryEligibility &eligibility,
    std::size_t maximum_owned_bytes) {
    return RigidCaptureTestAccess::capture(
        renderer, node, context, eligibility, maximum_owned_bytes);
}

bool RigidCaptureTestHook::validate_captured_original_rigid(
    VulkanFrameRenderer &renderer, const CapturedNativeRigid &captured) {
    return RigidCaptureTestAccess::validate(renderer, captured);
}

std::vector<NativeGroundRangeAdmission> RigidCaptureTestHook::native_geometry_admissions(
    VulkanFrameRenderer &renderer, const std::shared_ptr<const cc::geometry::Resource> &resource,
    const ::platform::ModelDrawContext &context,
    const std::vector<cc::geometry::Material> &materials) {
    return RigidCaptureTestAccess::baseline_admissions(renderer, resource, context, materials);
}

std::shared_ptr<mw34::materials::SurfaceDecodedBudget> RigidCaptureTestHook::surface_budget(
    VulkanFrameRenderer &renderer) {
    return RigidCaptureTestAccess::surface_budget(renderer);
}

void RigidCaptureTestHook::set_mission_and_environment(
    VulkanFrameRenderer &renderer, std::string mission_id,
    std::shared_ptr<const ::platform::prepared::EnvironmentSelection> environment) {
    RigidCaptureTestAccess::set_mission_and_environment(
        renderer, std::move(mission_id), std::move(environment));
}

void RigidCaptureTestHook::seed_authored_normal(
    VulkanFrameRenderer &renderer, const mw34::materials::SurfaceKey &key,
    mw34::materials::WorldNormalCache::TextureRecord record) {
    RigidCaptureTestAccess::seed_authored_normal(renderer, key, std::move(record));
}

void RigidCaptureTestHook::seed_authored_no_normal(
    VulkanFrameRenderer &renderer, const mw34::materials::SurfaceKey &key) {
    RigidCaptureTestAccess::seed_authored_no_normal(renderer, key);
}

void RigidCaptureTestHook::mutate_normal_record(
    VulkanFrameRenderer &renderer, int index, std::uint32_t width, std::uint32_t height,
    std::uint64_t hash, std::vector<std::uint32_t> pixels) {
    RigidCaptureTestAccess::mutate_normal_record(
        renderer, index, width, height, hash, std::move(pixels));
}

void RigidCaptureTestHook::advance_group_epoch(VulkanFrameRenderer &renderer) {
    RigidCaptureTestAccess::advance_group_epoch(renderer);
}

std::uint64_t RigidCaptureTestHook::group_epoch(const VulkanFrameRenderer &renderer) {
    return RigidCaptureTestAccess::group_epoch(renderer);
}

void RigidCaptureTestHook::set_slot_surface_key(
    VulkanFrameRenderer &renderer, int handle, const mw34::materials::SurfaceKey &key) {
    RigidCaptureTestAccess::set_slot_surface_key(renderer, handle, key);
}

void RigidCaptureTestHook::set_slot_version(
    VulkanFrameRenderer &renderer, int handle, std::uint64_t version) {
    RigidCaptureTestAccess::set_slot_version(renderer, handle, version);
}

void RigidCaptureTestHook::set_slot_group_epoch(
    VulkanFrameRenderer &renderer, int handle, std::uint64_t epoch) {
    RigidCaptureTestAccess::set_slot_group_epoch(renderer, handle, epoch);
}

std::array<bool, 2> RigidCaptureTestHook::texture_cache_state(
    VulkanFrameRenderer &renderer, int handle) {
    return RigidCaptureTestAccess::texture_cache_state(renderer, handle);
}

void RigidCaptureTestHook::set_slot_pixels(
    VulkanFrameRenderer &renderer, int handle, unsigned width, unsigned height,
    std::vector<std::uint32_t> pixels) {
    RigidCaptureTestAccess::set_slot_pixels(renderer, handle, width, height, std::move(pixels));
}
} // namespace testing

} // namespace cc_mw3_re
