#include "frontend/sdl/gpu_hud.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>

#include "frontend/sdl/sdl_render3d.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/ztwod/twod_host.h"
#include "platform/rgb565.hpp"
#include "upgrades/hud/hud_records.h"

namespace sdlfe {
namespace {
namespace rgb565 = ::platform::rgb565;
class FloatScope {
 public:
  FloatScope() {
    std::feholdexcept(&saved_);
    std::fesetround(FE_TONEAREST);
  }
  ~FloatScope() { std::fesetenv(&saved_); }

 private:
  std::fenv_t saved_{};
};
void fold(uint64_t& hash, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    hash ^= uint8_t(value >> (8 * i));
    hash *= 0x100000001b3ULL;
  }
}
const char* normalize_reason(const char* operation) {
  return (operation && *operation) ? operation : "unknown write";
}
void bump_bounded_reason(std::map<std::string, uint64_t>& reasons, const char* key,
                         uint64_t* count_out = nullptr) {
  auto found = reasons.find(key);
  if (found != reasons.end()) {
    const uint64_t count = ++found->second;
    if (count_out) *count_out = count;
    return;
  }
  const auto other_it = reasons.find("other");
  const size_t distinct_keys = reasons.size() - (other_it != reasons.end() ? 1 : 0);
  const char* actual_key = distinct_keys < GpuHud::kMaxReasonKeys ? key : "other";
  const uint64_t count = ++reasons[actual_key];
  if (count_out) *count_out = count;
}
void log_first_use_reason(std::set<std::string>& logged, const char* key) {
  if (logged.find(key) != logged.end()) return;
  const auto other_it = logged.find("other");
  const size_t distinct_keys = logged.size() - (other_it != logged.end() ? 1 : 0);
  const char* actual_key = distinct_keys < GpuHud::kMaxReasonKeys ? key : "other";
  if (logged.insert(actual_key).second) {
    std::fprintf(stderr, "GPU HUD: using native shadow composition for %s\n", actual_key);
  }
}
}  // namespace
GpuHud::GpuHud(FrameRenderer& renderer, const HudOptions& options,
               const HudArtworkSelection& selection)
    : renderer_(renderer), options_(options) {
  // Original mode rejects before any decode: the standalone roots and the
  // selection's named images are all left unread (the original-mode bypass).
  if (options.mode != "core-critical")
    throw std::runtime_error("GPU HUD requires core-critical mode");
  // The combined decode ceiling: the input may only tighten the contract's.
  decode_limit_ = std::min(selection.decoded_limit_bytes, platform::kHudDecodeLimitBytes);
  // Native lookup name to public catalogue key, from the fixed contract table.
  for (const auto& [public_name, native_name] : mech3::hud_artwork_native_names())
    native_to_key_[native_name] = public_name;
  const std::set<std::string> catalogue(mech3::hud_artwork_catalogue().begin(),
                                        mech3::hud_artwork_catalogue().end());
  for (const auto& directory : options.artwork) {
    // Standalone roots charge the combined decoded-image ceiling through the
    // loader itself (combined_bytes), so pack decodes see only what is left.
    // An overbudget record is skipped there, never thrown; first identity
    // wins across inputs, as before.
    auto loaded = platform::load_hud_artwork(directory, &decoded_bytes_, decode_limit_);
    for (auto& [identity, image] : loaded) {
      const auto existing = artwork_.find(identity);
      if (existing == artwork_.end()) {
        artwork_.emplace(identity, std::move(image));
        artwork_roots_.emplace(identity, directory);
        continue;
      }
      const auto& prior = *existing->second;
      const auto& incoming = *image;
      if (prior.width != incoming.width || prior.height != incoming.height ||
          prior.u0 != incoming.u0 || prior.v0 != incoming.v0 || prior.u1 != incoming.u1 ||
          prior.v1 != incoming.v1 || prior.pixels != incoming.pixels) {
        std::fprintf(stderr, "GPU HUD: conflicting identity %016llx; keeping %s, skipping %s\n",
                     static_cast<unsigned long long>(identity), artwork_roots_.at(identity).c_str(),
                     directory.c_str());
      }
    }
  }
  // Selected packs in order: named records first (each distinct source+path
  // decoded once, failures cached and charged nothing), then each pack's
  // legacy bindings (already-decoded values charged by pack source + path).
  for (const auto& pack : selection.packs) {
    PackReady ready;
    ready.source = pack.source;
    auto named_candidates = pack.named;
    std::stable_sort(named_candidates.begin(), named_candidates.end(),
                     [](const auto& left, const auto& right) { return left.key < right.key; });
    for (const auto& candidate : named_candidates) {
      NamedReady named;
      named.key = candidate.key;
      named.binding = candidate.binding;
      // A record must be in the catalogue and validated before it can claim
      // a name: others are never decoded; undecodable ones fall through at
      // draw time.
      if (candidate.valid && catalogue.count(candidate.key))
        named.image = decode_named(pack.source, candidate);
      ready.named.push_back(std::move(named));
    }
    auto legacy_bindings = pack.legacy;
    std::stable_sort(legacy_bindings.begin(), legacy_bindings.end(),
                     [](const auto& left, const auto& right) {
                       return left.binding < right.binding;
                     });
    for (const auto& binding : legacy_bindings) {
      LegacyReady legacy;
      legacy.binding = binding.binding;
      legacy.source = pack.source;
      for (const auto& [identity, image] : binding.artwork) {
        const auto path = binding.image_paths.find(identity);
        // The value seam requires a path label per supplied image: the pack's
        // source plus that path is the shared charge key with named records.
        if (path == binding.image_paths.end()) continue;
        if (charge_image_path(pack.source, path->second, image))
          legacy.artwork.emplace(identity, image);
      }
      auto legacy_files = binding.files;
      std::stable_sort(legacy_files.begin(), legacy_files.end(),
                       [](const auto& left, const auto& right) {
                         return left.identity < right.identity;
                       });
      for (const auto& file : legacy_files) {
        if (legacy.artwork.count(file.identity)) continue;
        if (auto image = decode_pack_image(pack.source, file.image_path, file.path))
          legacy.artwork.emplace(file.identity, std::move(image));
      }
      has_pack_legacy_ = has_pack_legacy_ || !legacy.artwork.empty();
      ready.legacy.push_back(std::move(legacy));
    }
    packs_ready_.push_back(std::move(ready));
  }
}
std::shared_ptr<const platform::HudImage> GpuHud::decode_pack_image(
    const std::string& source, const std::string& image_path, const std::string& path) {
  // Filesystem locations can differ for entries sharing a manifest pack id.
  // Charge identity is the pack id and its relative image path, but the decode
  // cache also needs the file actually opened: two installed folders can hold
  // different files under the same relative path.
  const ImageKey id{source, image_path};
  const NamedCacheKey cache_key{id, path};
  const auto found = named_cache_.find(cache_key);
  if (found != named_cache_.end()) return found->second;
  std::shared_ptr<const platform::HudImage> image;
  try {
    if (image_path.empty()) throw std::runtime_error("Missing pack-relative image path");
    const auto earlier_charge = charged_paths_.find(id);
    const bool charged = earlier_charge != charged_paths_.end();
    const uint64_t remaining = decoded_bytes_ < decode_limit_ ? decode_limit_ - decoded_bytes_ : 0;
    // Earlier legacy entries reserve this resource too. It still needs decoding,
    // but its successful decode must not consume the same charge a second time.
    // A file opened from another installed folder may be larger than the one
    // charged, so it may use only that charge plus what is left, never the whole limit.
    const uint64_t allowed = charged ? std::min(decode_limit_, earlier_charge->second + remaining)
                                     : remaining;
    // The path is UTF-8 (content_io::utf8); a plain std::string would be read in
    // the Windows code page and miss non-ASCII folders.
    image = platform::load_hud_image(std::filesystem::u8path(path), allowed);
    if (!charged) {
      const uint64_t bytes = uint64_t(image->width) * image->height * 4;
      charged_paths_[id] = bytes;
      decoded_bytes_ += bytes;
    }
  } catch (const std::exception&) {
    image.reset();
    std::fprintf(stderr,
                 "GPU HUD: image %s from %s is undecodable or exceeds the combined decoded "
                 "byte limit; excluded\n",
                 image_path.c_str(), source.c_str());
  }
  named_cache_.emplace(cache_key, image);  // failures are cached too, without a charge
  return image;
}
std::shared_ptr<const platform::HudImage> GpuHud::decode_named(
    const std::string& source, const HudNamedCandidate& candidate) {
  return decode_pack_image(source, candidate.image_path, candidate.path);
}
bool GpuHud::charge_image_path(const std::string& source, const std::string& path,
                               const std::shared_ptr<const platform::HudImage>& image) {
  // One charge per pack/source + image path, shared by named and legacy
  // records, losers included. The charge is inserted ONLY on acceptance: the
  // budget only shrinks, so a rejected path can never fit later.
  if (!image || !image->width || !image->height || image->width > 8192 ||
      image->height > 8192 ||
      image->pixels.size() != size_t(image->width) * image->height ||
      !std::isfinite(image->u0) || !std::isfinite(image->v0) || !std::isfinite(image->u1) ||
      !std::isfinite(image->v1) || image->u0 < 0 || image->v0 < 0 || image->u0 >= image->u1 ||
      image->v0 >= image->v1 || image->u1 > 1 || image->v1 > 1)
    return false;  // malformed already-decoded value: never accepted
  // An empty label would merge every unlabeled image in the pack into one
  // charge, so it is rejected like a named record without a path.
  if (path.empty()) return false;
  const ImageKey id{source, path};
  if (charged_paths_.count(id)) return true;  // already charged once
  const uint64_t bytes = uint64_t(image->width) * image->height * 4;
  if (decoded_bytes_ > decode_limit_ || bytes > decode_limit_ - decoded_bytes_) {
    std::fprintf(stderr,
                 "GPU HUD: image %s from %s exceeds the combined decoded byte limit; excluded\n",
                 path.c_str(), source.c_str());
    return false;
  }
  decoded_bytes_ += bytes;
  charged_paths_[id] = bytes;
  return true;
}
void GpuHud::record_redundant(const std::string& key, const std::string& source, size_t binding,
                              size_t legacy_binding) {
  for (const auto& win : redundant_wins_)
    if (win.key == key && win.source == source && win.binding == binding &&
        win.legacy_binding == legacy_binding)
      return;
  redundant_wins_.push_back({key, source, binding, legacy_binding});
  std::fprintf(stderr,
               "GPU HUD: hud-redundant: named %s from %s binding %zu wins over that pack's "
               "legacy binding %zu\n",
               key.c_str(), source.c_str(), binding, legacy_binding);
}
std::shared_ptr<const platform::HudImage> GpuHud::lookup_pack_artwork(const zimg::Texture* source,
                                                                      uint64_t identity) {
  // The native lookup name comes from the host's side table, so a shared name
  // replaces every use and changed base pixels cannot break the lookup.
  const std::string* native = ztwod::host().image_name(source);
  std::string key;
  if (native) {
    const auto found = native_to_key_.find(*native);
    if (found != native_to_key_.end()) key = found->second;
  }
  for (const auto& pack : packs_ready_) {
    // Within one pack the named record for this public key comes before the
    // pack's own matching legacy bindings (a named win over a matching legacy
    // record in the same pack is hud-redundant, recorded with its evidence).
    if (!key.empty()) {
      for (const auto& candidate : pack.named) {
        // Invalid or undecodable candidates fall through.
        if (candidate.key != key || !candidate.image) continue;
        for (const auto& legacy : pack.legacy)
          if (legacy.artwork.count(identity))
            record_redundant(key, pack.source, candidate.binding, legacy.binding);
        ++hits_;
        return candidate.image;  // copied, not moved: later draws in the frame reuse it
      }
    }
    for (const auto& legacy : pack.legacy) {
      const auto found = legacy.artwork.find(identity);
      if (found != legacy.artwork.end()) {
        ++hits_;
        return found->second;
      }
    }
  }
  return nullptr;
}
GpuHud::~GpuHud() {
  cancel();
  for (const auto& item : resources_) renderer_.release_texture(item.second.texture);
  for (const auto &item : static_textures_)
      renderer_.release_texture(item.texture);
  std::fprintf(stderr,
               "GPU HUD: %llu layers, %llu images, %llu artwork hits, %llu text hits, %llu points, "
               "%llu spans, %llu lines, %llu circles, %llu static overlays; native CPU shadow "
               "retained\n",
               static_cast<unsigned long long>(layers_), static_cast<unsigned long long>(images_),
               static_cast<unsigned long long>(hits_), static_cast<unsigned long long>(text_hits_),
               static_cast<unsigned long long>(points_), static_cast<unsigned long long>(spans_),
               static_cast<unsigned long long>(lines_), static_cast<unsigned long long>(circles_),
               static_cast<unsigned long long>(static_overlays_));
  std::fprintf(stderr, "GPU HUD compatibility composition: %llu layers\n",
               static_cast<unsigned long long>(shadow_layers_));
  for (const auto& [reason, count] : shadow_reasons_)
    std::fprintf(stderr, "GPU HUD compatibility: %s %llu\n", reason.c_str(),
                 static_cast<unsigned long long>(count));
}
void GpuHud::begin(const uint16_t* target, int width, int height, int pitch, int output_height) {
  begin_frame(target, width, height, pitch, output_height, false, false, false);
}
bool GpuHud::begin_observation(const uint16_t* target, int width, int height, int pitch,
                               int output_height) {
  // Observation is a diagnostic: it never throws and never competes for the draw observer.
  // When another target already owns it, or the target is unusable, skip this frame.
  if (zrndr::draw_observer() || !target || width <= 0 || height <= 0 || width > 8192 ||
      height > 8192 || pitch < int64_t(width) * 2 || (pitch & 1) != 0)
    return false;
  begin_frame(target, width, height, pitch, output_height, true, false, false);
  return true;
}
bool GpuHud::begin_menu(const uint16_t* target, int width, int height, int pitch, int output_height,
                        bool skip_background_source) {
  // Menu recording never throws out of frame clear and never competes for an active draw observer.
  if (zrndr::draw_observer() || !target || width <= 0 || height <= 0 || width > 8192 ||
      height > 8192 || pitch < int64_t(width) * 2 || (pitch & 1) != 0)
    return false;
  begin_frame(target, width, height, pitch, output_height, false, true, skip_background_source);
  return true;
}
void GpuHud::set_resource_cache_limits(size_t max_resources, uint64_t max_bytes) {
  max_cached_resources_ = std::max<size_t>(1, max_resources);
  max_cached_resource_bytes_ = std::max<uint64_t>(4, max_bytes);
  evict_old_resources();
}
void GpuHud::remove_resolved_cache_entry(const platform::HudImage* image) {
  for (auto it = resolved_cache_.begin(); it != resolved_cache_.end();) {
    auto& bucket = it->second;
    bucket.erase(std::remove_if(bucket.begin(), bucket.end(),
                                [image](const auto& entry) { return entry.get() == image; }),
                 bucket.end());
    if (bucket.empty())
      it = resolved_cache_.erase(it);
    else
      ++it;
  }
}
void GpuHud::evict_old_resources() {
  while (resources_.size() > max_cached_resources_ ||
         resource_bytes_ > max_cached_resource_bytes_) {
    auto oldest = resources_.end();
    for (auto it = resources_.begin(); it != resources_.end(); ++it) {
      // Never evict textures referenced by the current frame.
      if (it->second.used >= frame_) continue;
      if (oldest == resources_.end() || it->second.used < oldest->second.used) {
        oldest = it;
      }
    }
    if (oldest == resources_.end()) break;
    remove_resolved_cache_entry(oldest->first);
    renderer_.release_texture(oldest->second.texture);
    resource_bytes_ -= oldest->second.image->pixels.size() * sizeof(uint32_t);
    resources_.erase(oldest);
  }
}
void GpuHud::begin_frame(const uint16_t* target, int width, int height, int pitch,
                         int output_height, bool observation_only, bool menu_mode,
                         bool skip_background_source) {
  FloatScope scope;
  if (zrndr::draw_observer()) throw std::runtime_error("Nested GPU HUD target");
  if (!target || width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
      pitch < int64_t(width) * 2)
    throw std::runtime_error("Invalid GPU HUD target");
  target_ = target;
  width_ = width;
  height_ = height;
  pitch_ = pitch;
  shadow_layer_ = false;
  observation_only_ = observation_only;
  menu_mode_ = menu_mode;
  menu_sealed_ = false;
  skip_menu_background_source_ = menu_mode && skip_background_source;
  menu_foreground_seen_ = false;
  menu_background_skipped_ = 0;
  menu_presentation_ = {};  // HD menu stage D is opted into per frame
  observed_draws_ = 0;
  frame_resolved_bytes_ = 0;
  frame_resolved_regions_ = 0;
  frame_stroke_vertices_ = 0;
  frame_stroke_commands_ = 0;
  frame_stats_ = {};
  density_ = std::max(1.f, float(output_height) / height);
  output_pixel_width_ = 1.f / density_;
  vertices_.clear();
  screen_2d_records_.clear();
  if (!observation_only_ && use_gpu_screen_2d())
    prepare_stroke_scratch();
  if (!observation_only_ && screen_2d_records_.capacity() == 0)
    screen_2d_records_.reserve(256);
  commands_.clear();
  menu_ripples_.clear();
  ++frame_;
  release_idle_static_textures();
  if (!observation_only_) {
    evict_old_resources();
    uint64_t source_bytes = 0;
    for (const auto& source : sources_)
      source_bytes += source.second.image->pixels.size() * sizeof(uint32_t);
    if (sources_.size() > 512 || source_bytes > 128 * 1024 * 1024) sources_.clear();
    uint64_t snapshot_bytes = 0;
    for (const auto& item : source_snapshots_) snapshot_bytes += item.second.bytes();
    if (source_snapshots_.size() > 512 || snapshot_bytes > 128 * 1024 * 1024)
      source_snapshots_.clear();
  }
  zrndr::set_draw_observer(this);
}
void GpuHud::cancel() {
  if (zrndr::draw_observer() == this) zrndr::set_draw_observer(nullptr);
  target_ = nullptr;
  vertices_.clear();
  screen_2d_records_.clear();
  commands_.clear();
  menu_ripples_.clear();
  observation_only_ = false;
  menu_mode_ = false;
  menu_sealed_ = false;
  skip_menu_background_source_ = false;
  menu_foreground_seen_ = false;
  menu_background_skipped_ = 0;
  frame_resolved_bytes_ = 0;
  frame_resolved_regions_ = 0;
  frame_stroke_vertices_ = 0;
  frame_stroke_commands_ = 0;
  frame_stats_ = {};
}
bool GpuHud::seal_menu() {
  if (!target_ || !menu_mode_) return false;
  FloatScope scope;
  if (zrndr::draw_observer() == this) zrndr::set_draw_observer(nullptr);
  target_ = nullptr;
  if (shadow_layer_) {
    ++shadow_layers_;
    frame_stats_.fallback = true;
    vertices_.clear();
    commands_.clear();
    menu_ripples_.clear();
    menu_mode_ = false;
    menu_sealed_ = false;
    return false;
  }
  if (commands_.empty() && menu_background_skipped_ == 0) {
    frame_stats_.fallback = false;
    menu_mode_ = false;
    menu_sealed_ = false;
    return false;
  }
  frame_stats_.fallback = false;
  menu_sealed_ = true;
  return true;
}
void GpuHud::collect_menu_textures(std::vector<int32_t>* out) const {
  if (!out || !menu_sealed_) return;
  for (const auto& command : commands_) {
    if (command.texture >= 0 &&
        std::find(out->begin(), out->end(), command.texture) == out->end()) {
      out->push_back(command.texture);
    }
  }
}
void GpuHud::record_menu_preflight_failure() {
  record_shadow_reason("texture preflight failed");
  ++shadow_layers_;
  frame_stats_.fallback = true;
  vertices_.clear();
  screen_2d_records_.clear();
  commands_.clear();
  menu_ripples_.clear();
  menu_mode_ = false;
  menu_sealed_ = false;
}
bool GpuHud::submit_menu(const platform::MenuBackgroundLayerRect* destination, bool manage_scene) {
  if (!menu_sealed_) return false;
  FloatScope scope;
  menu_sealed_ = false;
  menu_mode_ = false;
  if (shadow_layer_) {
    ++shadow_layers_;
    frame_stats_.fallback = true;
    vertices_.clear();
    commands_.clear();
    menu_ripples_.clear();
    return false;
  }
  if (commands_.empty() && menu_background_skipped_ == 0) return false;
  if (manage_scene) {
    try {
      std::vector<int32_t> preflight_textures;
      for (const auto& command : commands_) {
        if (command.texture >= 0 &&
            std::find(preflight_textures.begin(), preflight_textures.end(), command.texture) ==
                preflight_textures.end()) {
          preflight_textures.push_back(command.texture);
        }
      }
      if (!preflight_textures.empty()) {
        renderer_.prepare_canvas_textures(preflight_textures);
      }
      if (has_menu_ripples())
          renderer_.prepare_menu_ripple();
    } catch (...) {
      record_menu_preflight_failure();
      return false;
    }
  }
  if (destination && width_ > 0 && height_ > 0) {
    const float scale_x = destination->width / float(width_);
    const float scale_y = destination->height / float(height_);
    for (auto& vertex : vertices_) {
      vertex.sx = destination->x + vertex.sx * scale_x;
      vertex.sy = destination->y + vertex.sy * scale_y;
    }
    for (auto& record : screen_2d_records_) {
      const auto kind = cc::geometry::screen_2d_kind(record);
      if (kind == cc::geometry::Screen2DKind::rect) {
        record.data0[0] = destination->x + record.data0[0] * scale_x;
        record.data0[1] = destination->y + record.data0[1] * scale_y;
        record.data0[2] = destination->x + record.data0[2] * scale_x;
        record.data0[3] = destination->y + record.data0[3] * scale_y;
      } else if (kind == cc::geometry::Screen2DKind::quad) {
        record.data0[0] = destination->x + record.data0[0] * scale_x;
        record.data0[1] = destination->y + record.data0[1] * scale_y;
        record.data0[2] = destination->x + record.data0[2] * scale_x;
        record.data0[3] = destination->y + record.data0[3] * scale_y;
        record.data1[0] = destination->x + record.data1[0] * scale_x;
        record.data1[1] = destination->y + record.data1[1] * scale_y;
        record.data1[2] = destination->x + record.data1[2] * scale_x;
        record.data1[3] = destination->y + record.data1[3] * scale_y;
      }
    }
  }
  int saved_x = 0, saved_y = 0, saved_width = 0, saved_height = 0;
  if (manage_scene) {
    renderer_.flush();
    renderer_.viewport(&saved_x, &saved_y, &saved_width, &saved_height);
    renderer_.set_viewport(0, 0, width_, height_);
    renderer_.begin_canvas_scene();
  }
  const float origin_x = destination ? destination->x : 0.f;
  const float origin_y = destination ? destination->y : 0.f;
  const float scale_x = destination && width_ > 0 ? destination->width / float(width_) : 1.f;
  const float scale_y = destination && height_ > 0 ? destination->height / float(height_) : 1.f;
  for (const auto& command : commands_) {
      if (command.ripple_index >= 0) {
          const auto &r = menu_ripples_.at(command.ripple_index);
          int32_t bound_left = 0;
          int32_t bound_top = 0;
          int32_t bound_right = width_;
          int32_t bound_bottom = height_;
          if (r.has_clip) {
              bound_left = std::max(bound_left, r.clip[0]);
              bound_top = std::max(bound_top, r.clip[1]);
              bound_right = std::min(bound_right, r.clip[2]);
              bound_bottom = std::min(bound_bottom, r.clip[3]);
          }
          if (bound_right <= bound_left || bound_bottom <= bound_top) {
              continue;
          }
          MenuRipplePass pass;
          pass.center_x = origin_x + (float(r.x) + 0.5f) * scale_x;
          pass.center_y = origin_y + (float(r.y) + 0.5f) * scale_y;
          pass.scale_x = scale_x;
          pass.scale_y = scale_y;
          pass.inner = float(r.inner);
          pass.outer = float(r.outer);
          pass.amplitude = float(r.amplitude);
          pass.wavelength = r.wavelength;
          pass.phase = r.phase;
          pass.has_clip = true;
          pass.clip_left = origin_x + float(bound_left) * scale_x;
          pass.clip_top = origin_y + float(bound_top) * scale_y;
          pass.clip_right = (destination && bound_right == width_)
                                ? origin_x + destination->width
                                : origin_x + float(bound_right) * scale_x;
          pass.clip_bottom = (destination && bound_bottom == height_)
                                 ? origin_y + destination->height
                                 : origin_y + float(bound_bottom) * scale_y;
          renderer_.apply_menu_ripple(pass);
          continue;
      }
    platform::DrawState state;
    state.texture = command.texture;
    state.blend = true;
    state.depth_always = true;
    state.depth_write = false;
    state.sharp = command.sharp;
    state.filter = command.filter;
    state.address_u = state.address_v = 3;
    if (renderer_.geometry_mode() != cc::geometry::Mode::legacy &&
        command.cpu_reason != cc::geometry::CpuReason::none) {
      state.cpu_diagnostic = {command.cpu_reason};
    }
    if (command.is_screen_2d) {
      const auto* records = screen_2d_records_.data() + command.first;
      const auto submitted = renderer_.submit_screen_2d(
          records, command.count, state, command.cpu_reason, command.clip, true);
      if (submitted != cc::geometry::Screen2DSubmission::submitted)
        draw_screen_2d_cpu_fallback(records, command.count, state, command.clip);
      continue;
    }
    renderer_.draw(command.primitive, vertices_.data() + command.first,
                   static_cast<int>(command.count), state);
  }
  if (manage_scene) {
    renderer_.end_scene();
    renderer_.set_viewport(saved_x, saved_y, saved_width, saved_height);
  }
  ++layers_;
  vertices_.clear();
  screen_2d_records_.clear();
  commands_.clear();
  menu_ripples_.clear();
  return true;
}
bool GpuHud::finish() {
  if (!target_) return false;
  FloatScope scope;
  if (zrndr::draw_observer() == this) zrndr::set_draw_observer(nullptr);
  target_ = nullptr;
  menu_mode_ = false;
  menu_sealed_ = false;
  if (shadow_layer_) {
    if (!observation_only_) ++shadow_layers_;
    frame_stats_.fallback = true;
    vertices_.clear();
    commands_.clear();
    menu_ripples_.clear();
    observation_only_ = false;
    return false;
  }
  if (observation_only_) {
    // An empty frame (nothing drawn) is not a fallback: only a shadow reason is.
    const bool observed = observed_draws_ != 0;
    frame_stats_.fallback = false;
    observation_only_ = false;
    vertices_.clear();
    commands_.clear();
    menu_ripples_.clear();
    return observed;
  }
  if (commands_.empty()) return false;
  try {
    std::vector<int32_t> preflight_textures;
    for (const auto& command : commands_) {
      if (command.texture >= 0 &&
          std::find(preflight_textures.begin(), preflight_textures.end(), command.texture) ==
              preflight_textures.end()) {
        preflight_textures.push_back(command.texture);
      }
    }
    if (!preflight_textures.empty()) {
        if (std::all_of(commands_.begin(), commands_.end(), [](const auto& command){ return command.texture < 0 || command.sharp; })) {
            renderer_.prepare_hud_textures(preflight_textures);
        } else {
            renderer_.prepare_canvas_textures(preflight_textures);
        }
    }
  } catch (...) {
    record_shadow_reason("texture preflight failed");
    ++shadow_layers_;
    frame_stats_.fallback = true;
    return false;
  }
  int x, y, width, height;
  renderer_.flush();
  renderer_.viewport(&x, &y, &width, &height);
  renderer_.set_viewport(0, 0, width_, height_);
  renderer_.begin_canvas_scene();
  for (const auto& command : commands_) {
    platform::DrawState state;
    state.texture = command.texture;
    state.blend = true;
    state.depth_always = true;
    state.depth_write = false;
    state.sharp = command.sharp;
    state.filter = command.filter;
    state.address_u = state.address_v = 3;
    if (renderer_.geometry_mode() != cc::geometry::Mode::legacy &&
        command.cpu_reason != cc::geometry::CpuReason::none) {
      state.cpu_diagnostic = {command.cpu_reason};
    }
    if (command.is_screen_2d) {
      const auto* records = screen_2d_records_.data() + command.first;
      const auto submitted = renderer_.submit_screen_2d(
          records, command.count, state, command.cpu_reason, command.clip, true);
      if (submitted != cc::geometry::Screen2DSubmission::submitted)
        draw_screen_2d_cpu_fallback(records, command.count, state, command.clip);
      continue;
    }
    renderer_.draw(command.primitive, vertices_.data() + command.first,
                   static_cast<int>(command.count), state);
  }
  renderer_.end_scene();
  renderer_.set_viewport(x, y, width, height);
  ++layers_;
  vertices_.clear();
  screen_2d_records_.clear();
  commands_.clear();
  menu_ripples_.clear();
  return true;
}
void GpuHud::record_shadow_reason(const char* operation) {
  const char* reason = normalize_reason(operation);
  if (observation_only_) {
    // Observation keeps counting every reason after the first, logs once per distinct reason
    // across frames, and stays out of the in-mission lifetime counters.
    shadow_layer_ = true;
    bump_bounded_reason(frame_stats_.shadow_reasons, reason);
    log_first_use_reason(logged_shadow_reasons_, reason);
    return;
  }
  if (shadow_layer_) return;
  shadow_layer_ = true;
  bump_bounded_reason(frame_stats_.shadow_reasons, reason);
  bump_bounded_reason(shadow_reasons_, reason);
  log_first_use_reason(logged_shadow_reasons_, reason);
  vertices_.clear();
  screen_2d_records_.clear();
  commands_.clear();
  menu_ripples_.clear();
}
void GpuHud::framebuffer_write(const void* target, const char* operation) {
  int x, y;
  if (!position(static_cast<const uint16_t*>(target), x, y)) return;
  record_shadow_reason(operation);
}
bool GpuHud::ripple(const void *target, int32_t x, int32_t y, int32_t inner, int32_t outer,
                    int32_t amplitude, float wavelength, float phase, const int32_t *clip_rect) {
    if (!menu_mode_ || observation_only_ || !renderer_.supports_gpu_menu_ripple())
        return false;
    if (shadow_layer_ || !target_)
        return true;
    if (target != target_ || zrndr::target2d().base != reinterpret_cast<const uint8_t *>(target_))
        return false;
    if (zrndr::target2d().format != 6) {
        record_shadow_reason("RGB555 target");
        return true;
    }
    if (zrndr::layer_cover().alpha != nullptr) {
        record_shadow_reason("ripple");
        return true;
    }
    if (outer < 1)
        outer = 0;
    if (inner > outer)
        inner = outer;
    else if (inner < 0)
        inner = 0;
    menu_foreground_seen_ = true;
    ++observed_draws_;
    if (inner == outer)
        return true;
    if (!std::isfinite(wavelength) || wavelength <= 0.f || !std::isfinite(phase)) {
        record_shadow_reason("ripple");
        return true;
    }
    int32_t clip_left = 0;
    int32_t clip_top = 0;
    int32_t clip_right = width_;
    int32_t clip_bottom = height_;
    if (clip_rect) {
        clip_left = std::max(clip_left, clip_rect[0]);
        clip_top = std::max(clip_top, clip_rect[1]);
        clip_right = std::min(clip_right, clip_rect[2]);
        clip_bottom = std::min(clip_bottom, clip_rect[3]);
    }
    if (clip_right <= clip_left || clip_bottom <= clip_top)
        return true;
    MenuRippleCommand ripple{x, y, inner, outer, amplitude, wavelength, phase};
    ripple.has_clip = true;
    ripple.clip[0] = clip_left;
    ripple.clip[1] = clip_top;
    ripple.clip[2] = clip_right;
    ripple.clip[3] = clip_bottom;
    menu_ripples_.push_back(ripple);
    commands_.push_back({-1, 0, 0, platform::Primitive::kFan, false,
                         platform::TextureFilter::kDefault, int(menu_ripples_.size() - 1)});
    return true;
}
void GpuHud::resolved_region(const uint16_t* destination, uint32_t width, uint32_t height,
                             uint32_t pitch_bytes, const char* operation) {
  if ((shadow_layer_ && !observation_only_) || !target_) return;
  FloatScope scope;
  int x = 0, y = 0;
  if (!destination || !position(destination, x, y) ||
      zrndr::target2d().base != reinterpret_cast<const uint8_t*>(target_)) {
    record_shadow_reason(operation);
    return;
  }
  if (zrndr::target2d().format != 6) {
    record_shadow_reason("RGB555 target");
    return;
  }
  if (zrndr::layer_cover().alpha != nullptr) {
    record_shadow_reason(operation);
    return;
  }
  // position() already refuses row padding, but the start must be checked here too: the
  // unsigned subtractions below would wrap to a huge limit if x or y ever reached the edge.
  const bool start_inside_surface = x >= 0 && y >= 0 && x < width_ && y < height_;
  if (!start_inside_surface || width == 0 || height == 0 ||
      pitch_bytes != static_cast<uint32_t>(pitch_) ||
      width > static_cast<uint32_t>(width_ - x) || height > static_cast<uint32_t>(height_ - y)) {
    record_shadow_reason(operation);
    return;
  }
  if (menu_mode_ && skip_menu_background_source_ && !menu_foreground_seen_ &&
      menu_background_skipped_ == 0 && operation &&
      std::strcmp(operation, "cursor restore") == 0) {
    // The live presenter only admits frames after fresh complete opaque background coverage,
    // which overwrites this restore; incomplete frames always use full current CPU shadow,
    // preserving cursor erase pixels. Only this exact cursor-restore prefix can be omitted.
    return;
  }
  const uint64_t bytes = uint64_t(width) * uint64_t(height) * sizeof(uint32_t);
  if (frame_resolved_regions_ >= kMaxFrameResolvedRegions || bytes > kMaxFrameResolvedBytes ||
      frame_resolved_bytes_ > kMaxFrameResolvedBytes - bytes) {
    record_shadow_reason("resolved region budget exceeded");
    return;
  }
  ++frame_resolved_regions_;
  frame_resolved_bytes_ += bytes;
  ++observed_draws_;
  ++frame_stats_.resolved_regions;
  menu_foreground_seen_ = true;
  if (observation_only_) return;
  try {
    const auto* base_bytes = reinterpret_cast<const uint8_t*>(destination);
    uint64_t hash = 0xcbf29ce484222325ULL;
    fold(hash, width);
    fold(hash, height);
    for (uint32_t row = 0; row < height; ++row) {
      const auto* src_row =
          reinterpret_cast<const uint16_t*>(base_bytes + size_t(row) * pitch_bytes);
      for (uint32_t col = 0; col < width; ++col) {
        const uint16_t px = src_row[col];
        hash ^= uint8_t(px & 0xffu);
        hash *= 0x100000001b3ULL;
        hash ^= uint8_t(px >> 8);
        hash *= 0x100000001b3ULL;
      }
    }
    std::shared_ptr<const platform::HudImage> resolved;
    auto bucket_it = resolved_cache_.find(hash);
    if (bucket_it != resolved_cache_.end()) {
      for (const auto& candidate : bucket_it->second) {
        if (candidate->width != width || candidate->height != height) continue;
        bool match = true;
        for (uint32_t row = 0; row < height && match; ++row) {
          const auto* src_row =
              reinterpret_cast<const uint16_t*>(base_bytes + size_t(row) * pitch_bytes);
          const uint32_t* dst_row = candidate->pixels.data() + size_t(row) * width;
          for (uint32_t col = 0; col < width; ++col) {
            if (dst_row[col] != rgb565::to_rgba8(src_row[col])) {
              match = false;
              break;
            }
          }
        }
        if (match) {
          resolved = candidate;
          break;
        }
      }
    }
    int handle = -1;
    if (resolved) {
      handle = texture(resolved);
    } else {
      auto created = std::make_shared<platform::HudImage>();
      created->width = width;
      created->height = height;
      created->pixels.resize(size_t(width) * height);
      for (uint32_t row = 0; row < height; ++row) {
        const auto* src_row =
            reinterpret_cast<const uint16_t*>(base_bytes + size_t(row) * pitch_bytes);
        uint32_t* dst_row = created->pixels.data() + size_t(row) * width;
        for (uint32_t col = 0; col < width; ++col) {
          dst_row[col] = rgb565::to_rgba8(src_row[col]);
        }
      }
      resolved = std::move(created);
      handle = texture(resolved);
      resolved_cache_[hash].push_back(resolved);
    }
    rectangle(float(x), float(y), float(x + int(width)), float(y + int(height)), 0xffffffffu,
              handle, 0.f, 0.f, 1.f, 1.f, platform::TextureFilter::kNearest);
    ++resolved_regions_;
  } catch (...) {
    record_shadow_reason("texture allocation failed");
  }
}
bool GpuHud::static_overlay(const uint16_t* origin, uint32_t width, uint32_t height,
                            uint32_t pitch_bytes, const uint8_t* painted) {
  // Decline where the overlay could not reproduce the canvas: another target, RGB555, bad
  // geometry, an exhausted budget, a frame already on the CPU canvas, menu frames, or the menu
  // coverage observation (which counts the static as a fallback, as geometry_bounds does).
  // Unlike resolved_region it accepts the mission's coverage plane, because it applies that
  // plane's rule to each painted pixel itself (below).
  if (shadow_layer_ || !target_ || observation_only_ || menu_mode_ || !painted) return false;
  FloatScope scope;
  int x = 0, y = 0;
  if (!origin || !position(origin, x, y) ||
      zrndr::target2d().base != reinterpret_cast<const uint8_t*>(target_) ||
      zrndr::target2d().format != 6)
    return false;
  const bool start_inside_surface = x >= 0 && y >= 0 && x < width_ && y < height_;
  if (!start_inside_surface || width == 0 || height == 0 ||
      pitch_bytes != static_cast<uint32_t>(pitch_) ||
      width > static_cast<uint32_t>(width_ - x) || height > static_cast<uint32_t>(height_ - y))
    return false;
  const uint64_t bytes = uint64_t(width) * uint64_t(height) * sizeof(uint32_t);
  if (frame_resolved_regions_ >= kMaxFrameResolvedRegions || bytes > kMaxFrameResolvedBytes ||
      frame_resolved_bytes_ > kMaxFrameResolvedBytes - bytes)
    return false;

  // What the canvas composition would show for each painted pixel, by the coverage plane's rule
  // (zrndr_blit.cpp cover_blend; the canvas upload keys the same way):
  // - it still holds the colour an earlier blend recorded there: the canvas shows that one blend,
  //   which this frame's GPU list has already drawn, so the overlay leaves the pixel alone
  //   (blending it again would double the blend);
  // - it is the layer key (0xf81f without a plane): the canvas erases it to the world, which an
  //   overlay drawn on top cannot do, so the whole static declines to the old fallback;
  // - anything else: opaque.
  // Every accepted texel is therefore fully opaque or fully transparent, where straight and
  // premultiplied alpha agree. static_fill never updates the plane, and its noise colours are not
  // the key, so in practice the painted pixels come out opaque.
  enum class Painted { kLeave, kOpaque };
  const zrndr::LayerCover& cover = zrndr::layer_cover();
  const auto* target_pixels = reinterpret_cast<const uint16_t*>(target_);
  const auto* base_bytes = reinterpret_cast<const uint8_t*>(origin);
  auto source_row = [&](uint32_t row) {
    return reinterpret_cast<const uint16_t*>(base_bytes + size_t(row) * pitch_bytes);
  };
  auto classify = [&](const uint16_t* source) {
    const uint16_t pixel = *source;
    if (!cover.alpha) return pixel == 0xf81f ? std::optional<Painted>{} : Painted::kOpaque;
    const size_t index = size_t(source - target_pixels);
    const bool recorded_blend =
        cover.alpha[index] != 0 && cover.colour && cover.colour[index] == pixel;
    if (recorded_blend) return std::optional<Painted>{Painted::kLeave};
    return pixel == cover.key ? std::optional<Painted>{} : Painted::kOpaque;
  };
  for (uint32_t row = 0; row < height; ++row) {
    const uint16_t* src_row = source_row(row);
    const uint8_t* mask_row = painted + size_t(row) * width;
    for (uint32_t col = 0; col < width; ++col)
      if (mask_row[col] && !classify(&src_row[col])) return false;
  }

  try {
    // Pixels the static did not paint are fully transparent, so the HD panel shows through.
    static_pixels_.resize(size_t(width) * height);
    for (uint32_t row = 0; row < height; ++row) {
      const uint16_t* src_row = source_row(row);
      const uint8_t* mask_row = painted + size_t(row) * width;
      uint32_t *dst_row = static_pixels_.data() + size_t(row) * width;
      for (uint32_t col = 0; col < width; ++col) {
        const bool opaque = mask_row[col] && *classify(&src_row[col]) == Painted::kOpaque;
        dst_row[col] = opaque ? rgb565::to_premultiplied_rgba8(src_row[col], 255) : 0u;
      }
    }
    const int handle = static_texture(width, height, static_pixels_);
    rectangle(float(x), float(y), float(x + int(width)), float(y + int(height)), 0xffffffffu,
              handle, 0.f, 0.f, 1.f, 1.f, platform::TextureFilter::kNearest);
    ++frame_resolved_regions_;
    frame_resolved_bytes_ += bytes;
    ++observed_draws_;
    ++frame_stats_.resolved_regions;
    ++frame_stats_.static_overlays;
    ++resolved_regions_;
    ++static_overlays_;
  } catch (...) {
    // The frame's GPU list can no longer show this static faithfully: fall back as before.
    record_shadow_reason("static overlay texture allocation failed");
  }
  return true;
}
int GpuHud::static_texture(uint32_t width, uint32_t height, const std::vector<uint32_t> &pixels) {
    const auto *bytes = reinterpret_cast<const uint8_t *>(pixels.data());
    for (auto &item : static_textures_) {
        // Draws are submitted when the frame finishes, so a texture already drawn this frame must
        // keep its pixels: a second panel of the same size needs its own.
        const bool drawn_this_frame = item.used == frame_;
        if (drawn_this_frame || item.width != width || item.height != height)
            continue;
        renderer_.update_texture(item.texture, static_cast<int>(width), static_cast<int>(height),
                                 bytes);
        item.used = frame_;
        return item.texture;
    }
    static_textures_.reserve(static_textures_.size() + 1); // so adding it below cannot throw
    const int handle =
        renderer_.create_texture(static_cast<int>(width), static_cast<int>(height), bytes, 1);
    if (handle < 0)
        throw std::runtime_error("GPU HUD static texture allocation failed");
    static_textures_.push_back({handle, width, height, frame_});
    return handle;
}
void GpuHud::release_idle_static_textures() {
    for (auto item = static_textures_.begin(); item != static_textures_.end();) {
        if (frame_ - item->used <= kStaticTextureIdleFrames) {
            ++item;
            continue;
        }
        renderer_.release_texture(item->texture);
        item = static_textures_.erase(item);
    }
}
int GpuHud::text_texture(const zimg::Texture *source,
                         const std::shared_ptr<const platform::HudImage> &image) {
    if (last_text_images_.size() > 512)
        last_text_images_.clear();
    std::weak_ptr<const platform::HudImage> &remembered = last_text_images_[source];
    const std::shared_ptr<const platform::HudImage> last_image = remembered.lock();
    const auto previous = resources_.find(last_image.get());
    const bool already_cached = resources_.count(image.get()) != 0;
    remembered = image;
    // Draws are submitted when the frame finishes, so a texture drawn this frame keeps its pixels.
    if (already_cached || previous == resources_.end() || previous->second.used == frame_ ||
        previous->second.image->width != image->width ||
        previous->second.image->height != image->height)
        return texture(image);
    renderer_.update_texture(previous->second.texture, static_cast<int>(image->width),
                             static_cast<int>(image->height),
                             reinterpret_cast<const uint8_t *>(image->pixels.data()));
    // The same entry, now holding the new image; its size in bytes is unchanged.
    auto entry = resources_.extract(previous);
    entry.key() = image.get();
    entry.mapped().image = image;
    entry.mapped().used = frame_;
    const int handle = entry.mapped().texture;
    resources_.insert(std::move(entry));
    return handle;
}
int GpuHud::texture(const std::shared_ptr<const platform::HudImage>& image) {
  auto found = resources_.find(image.get());
  if (found != resources_.end()) {
    found->second.used = frame_;
    return found->second.texture;
  }
  const int handle =
      renderer_.create_texture(static_cast<int>(image->width), static_cast<int>(image->height),
                               reinterpret_cast<const uint8_t*>(image->pixels.data()), 1);
  if (handle < 0) throw std::runtime_error("GPU HUD texture allocation failed");
  try {
    resources_.emplace(image.get(), Resource{image, handle, frame_});
  } catch (...) {
    renderer_.release_texture(handle);
    throw;
  }
  resource_bytes_ += image->pixels.size() * sizeof(uint32_t);
  evict_old_resources();
  return handle;
}
bool GpuHud::use_gpu_screen_2d() const {
  const auto mode = renderer_.geometry_mode();
  return (mode == cc::geometry::Mode::partial || mode == cc::geometry::Mode::gpu) &&
         renderer_.supports_gpu_screen_2d();
}
void GpuHud::append_screen_2d(const cc::geometry::Screen2DRecord& record,
                              cc::geometry::CpuReason cpu_reason,
                              const cc::geometry::Screen2DClip& clip) {
  const auto kind = cc::geometry::screen_2d_kind(record);
  const bool can_batch =
      !commands_.empty() &&
      commands_.back().is_screen_2d &&
      commands_.back().ripple_index < 0 &&
      commands_.back().cpu_reason == cpu_reason &&
      commands_.back().screen_2d_kind == kind &&
      (record.kind_flags & cc::geometry::kScreen2DCircleStart) == 0 &&
      ((record.kind_flags ^ screen_2d_records_.back().kind_flags) &
       cc::geometry::kScreen2DStrokeUnclipped) == 0 &&
      commands_.back().clip == clip &&
      commands_.back().first + commands_.back().count == screen_2d_records_.size();
  if (can_batch) {
    screen_2d_records_.push_back(record);
    ++commands_.back().count;
    return;
  }
  const unsigned first = static_cast<unsigned>(screen_2d_records_.size());
  screen_2d_records_.push_back(record);
  commands_.push_back({-1, first, 1u, platform::Primitive::kFan, false,
                       platform::TextureFilter::kDefault, -1, cpu_reason,
                       true, kind, clip});
}
void GpuHud::draw_screen_2d_cpu_fallback(const cc::geometry::Screen2DRecord* records, size_t count,
                                         const platform::DrawState& state,
                                         const cc::geometry::Screen2DClip& clip) {
  if (!records || count == 0)
    return;
  FloatScope scope;
  const StrokeClip stroke_clip{
      clip.active ? float(clip.left) : 0.f,
      clip.active ? float(clip.top) : 0.f,
      clip.active ? float(clip.right) : float(width_),
      clip.active ? float(clip.bottom) : float(height_)};
  for (size_t index = 0; index < count; ++index) {
    const auto& record = records[index];
    const auto kind = cc::geometry::screen_2d_kind(record);
    if (kind == cc::geometry::Screen2DKind::rect &&
        state.cpu_diagnostic.reason == cc::geometry::CpuReason::screen_2d_canvas_stroke) {
      std::vector<platform::TLVertex> strip;
      strip.reserve(4 + (count - index - 1) * 6);
      for (; index < count; ++index) {
        const auto &pixel = records[index];
        const platform::TLVertex upper_left{pixel.data0[0], pixel.data0[1], 0, 1,
                                            pixel.diffuse, 0, 0, 0};
        if (!strip.empty()) {
          const auto last = strip.back();
          strip.push_back(last);
          strip.push_back(upper_left);
        }
        strip.push_back(upper_left);
        strip.push_back({pixel.data0[2], pixel.data0[1], 0, 1, pixel.diffuse, 0, 0, 0});
        strip.push_back({pixel.data0[0], pixel.data0[3], 0, 1, pixel.diffuse, 0, 0, 0});
        strip.push_back({pixel.data0[2], pixel.data0[3], 0, 1, pixel.diffuse, 0, 0, 0});
      }
      renderer_.draw(platform::Primitive::kStrip, strip.data(), int(strip.size()), state);
      return;
    }
    if (kind == cc::geometry::Screen2DKind::rect) {
      const float x0 = record.data0[0];
      const float y0 = record.data0[1];
      const float x1 = record.data0[2];
      const float y1 = record.data0[3];
      const float z = record.data1[0];
      const float rhw = record.data1[1] > 0.f ? record.data1[1] : 1.f;
      const platform::TLVertex quad[4]{
          {x0, y0, z, rhw, record.diffuse, record.specular, 0, 0},
          {x1, y0, z, rhw, record.diffuse, record.specular, 1, 0},
          {x1, y1, z, rhw, record.diffuse, record.specular, 1, 1},
          {x0, y1, z, rhw, record.diffuse, record.specular, 0, 1}};
      renderer_.draw(platform::Primitive::kFan, quad, 4, state);
    } else if (kind == cc::geometry::Screen2DKind::quad) {
      const platform::TLVertex quad[4]{
          {record.data0[0], record.data0[1], record.data2[0],
           record.data2[0] > 0.f ? record.data2[0] : 1.f, record.diffuse, record.specular, 0, 0},
          {record.data0[2], record.data0[3], record.data2[1],
           record.data2[1] > 0.f ? record.data2[1] : 1.f, record.diffuse, record.specular, 0, 0},
          {record.data1[0], record.data1[1], record.data2[2],
           record.data2[2] > 0.f ? record.data2[2] : 1.f, record.diffuse, record.specular, 0, 0},
          {record.data1[2], record.data1[3], record.data2[3],
           record.data2[3] > 0.f ? record.data2[3] : 1.f, record.diffuse, record.specular, 0, 0}};
      renderer_.draw(platform::Primitive::kFan, quad, 4, state);
    } else if (kind == cc::geometry::Screen2DKind::stroke_segment) {
      // A record run retains the source polyline boundary. Rebuild whole strips,
      // including their original diagonals and arithmetic, before clipping.
      const size_t segments = record.segment_count;
      if (!segments || segments > count - index)
        throw std::runtime_error("Invalid screen-2D fallback stroke run");
      std::vector<StrokeVertex> core_pos(segments + 1), core_neg(segments + 1);
      std::vector<StrokeVertex> outer_pos(segments + 1), outer_neg(segments + 1);
      const bool closed = (record.kind_flags & cc::geometry::kScreen2DStrokeClosed) != 0;
      if (segments == 1) {
        const float direction_x = record.data2[1], direction_y = record.data2[2];
        const float start_x = record.data0[0] - direction_x * .5f;
        const float start_y = record.data0[1] - direction_y * .5f;
        const float core_length = record.data2[3] + 1.f, feather = record.data2[0];
        const auto corner = [&](float along, float across, float alpha) {
          return StrokeVertex{start_x + direction_x * along - direction_y * across,
                              start_y + direction_y * along + direction_x * across, alpha};
        };
        core_pos[0] = corner(0, .5f, 255);
        core_pos[1] = corner(core_length, .5f, 255);
        core_neg[1] = corner(core_length, -.5f, 255);
        core_neg[0] = corner(0, -.5f, 255);
        outer_pos[0] = corner(-feather, .5f + feather, 0);
        outer_pos[1] = corner(core_length + feather, .5f + feather, 0);
        outer_neg[1] = corner(core_length + feather, -.5f - feather, 0);
        outer_neg[0] = corner(-feather, -.5f - feather, 0);
      } else {
        for (size_t point = 0; point <= segments; ++point) {
          const auto &part = records[index + std::min(point, segments - 1)];
          const bool last = point == segments;
          const float cx = part.data0[last ? 2 : 0], cy = part.data0[last ? 3 : 1];
          const float dx = part.data2[1], dy = part.data2[2];
          const float nx = -dy, ny = dx;
          const bool start_cap = point == 0 && !closed;
          const bool end_cap = last && !closed;
          const float mx = part.data1[last ? 2 : 0], my = part.data1[last ? 3 : 1];
          const auto pair = [&](float half, float alpha, StrokeVertex &pos, StrokeVertex &neg) {
            if (start_cap) {
              pos = {cx - dx * half + nx * half, cy - dy * half + ny * half, alpha};
              neg = {cx - dx * half - nx * half, cy - dy * half - ny * half, alpha};
            } else if (end_cap) {
              pos = {cx + dx * half + nx * half, cy + dy * half + ny * half, alpha};
              neg = {cx + dx * half - nx * half, cy + dy * half - ny * half, alpha};
            } else {
              pos = {cx + mx * half, cy + my * half, alpha};
              neg = {cx - mx * half, cy - my * half, alpha};
            }
          };
          pair(.5f, 255, core_pos[point], core_neg[point]);
          pair(.5f + part.data2[0], 0, outer_pos[point], outer_neg[point]);
        }
      }
      StrokeBatch batch;
      batch.vertex_budget = kMaxFrameStrokeVertices;
      batch.command_budget = kMaxFrameStrokeCommands;
      std::vector<StrokeVertex> strip;
      for (size_t point = 0; point <= segments; ++point) {
        strip.push_back(core_pos[point]);
        strip.push_back(core_neg[point]);
      }
      clip_stroke_strip(strip, stroke_clip, record.diffuse, batch);
      strip.clear();
      for (size_t point = 0; point <= segments; ++point) {
        strip.push_back(core_pos[point]);
        strip.push_back(outer_pos[point]);
      }
      if (closed) {
        clip_stroke_strip(strip, stroke_clip, record.diffuse, batch);
        strip.clear();
        for (size_t point = 0; point <= segments; ++point) {
          strip.push_back(core_neg[point]);
          strip.push_back(outer_neg[point]);
        }
      } else {
        for (size_t point = segments + 1; point-- > 0;) {
          strip.push_back(core_neg[point]);
          strip.push_back(outer_neg[point]);
        }
        strip.push_back(core_pos[0]);
        strip.push_back(outer_pos[0]);
      }
      clip_stroke_strip(strip, stroke_clip, record.diffuse, batch);
      for (const auto &cmd : batch.commands)
        renderer_.draw(cmd.primitive, batch.vertices.data() + cmd.first, int(cmd.count), state);
      index += segments - 1;
    } else if (kind == cc::geometry::Screen2DKind::stroke_circle) {
      const size_t segments = record.segment_count;
      if (!segments || segments * 3 > count - index)
        throw std::runtime_error("Invalid screen-2D fallback circle run");
      const float inner = record.data0[2] - .5f, outer = record.data0[2] + .5f;
      const float feather = record.data0[3];
      StrokeBatch batch;
      batch.vertex_budget = kMaxFrameStrokeVertices;
      batch.command_budget = kMaxFrameStrokeCommands;
      for (size_t ring = 0; ring < 3; ++ring) {
        float r_in = inner, r_out = outer;
        if (ring == 1) {
          r_in = std::max(0.f, inner - feather);
          r_out = inner;
        } else if (ring == 2) {
          r_in = outer;
          r_out = outer + feather;
        }
        const float a_in = ring == 1 ? 0.f : 255.f;
        const float a_out = ring == 2 ? 0.f : 255.f;
        std::vector<StrokeVertex> strip;
        for (size_t segment = 0; segment < segments; ++segment) {
          const auto &part = records[index + ring * segments + segment];
          strip.push_back({part.data0[0] + part.data1[0] * r_in,
                           part.data0[1] + part.data1[1] * r_in, a_in});
          strip.push_back({part.data0[0] + part.data1[0] * r_out,
                           part.data0[1] + part.data1[1] * r_out, a_out});
        }
        const auto first_inner = strip[0], first_outer = strip[1];
        strip.push_back(first_inner);
        strip.push_back(first_outer);
        clip_stroke_strip(strip, stroke_clip, record.diffuse, batch);
      }
      for (const auto &cmd : batch.commands)
        renderer_.draw(cmd.primitive, batch.vertices.data() + cmd.first, int(cmd.count), state);
      index += segments * 3 - 1;
    }
  }
}
void GpuHud::append(platform::TLVertex vertex, int image, platform::Primitive primitive,
                    bool sharp, platform::TextureFilter filter,
                    cc::geometry::CpuReason cpu_reason) {
  commands_.push_back({image, static_cast<unsigned>(vertices_.size()), 0, primitive, sharp, filter,
                       -1, cpu_reason});
  vertices_.push_back(vertex);
  ++commands_.back().count;
}
void GpuHud::rectangle(float x0, float y0, float x1, float y1, uint32_t colour, int image, float u0,
                       float v0, float u1, float v1, platform::TextureFilter filter) {
  if (image < 0 && use_gpu_screen_2d()) {
    cc::geometry::Screen2DRecord record{};
    record.data0[0] = x0;
    record.data0[1] = y0;
    record.data0[2] = x1;
    record.data0[3] = y1;
    record.data1[0] = 0.f;
    record.data1[1] = 1.f;
    record.diffuse = colour;
    record.specular = 0u;
    record.kind_flags = static_cast<uint32_t>(cc::geometry::Screen2DKind::rect);
    append_screen_2d(record, cc::geometry::CpuReason::screen_2d_canvas_rectangle, {});
    return;
  }
  // Untextured canvas rectangles need attribution without changing sharp's sampling policy.
  auto cpu_reason = cc::geometry::CpuReason::none;
  if (image < 0 && renderer_.geometry_mode() != cc::geometry::Mode::legacy)
    cpu_reason = cc::geometry::CpuReason::screen_2d_canvas_rectangle;
  append({x0, y0, 0, 1, colour, 0, u0, v0}, image, platform::Primitive::kFan, image >= 0, filter,
         cpu_reason);
  // One fan must retain its four vertices; subsequent rectangles are separate.
  vertices_.push_back({x1, y0, 0, 1, colour, 0, u1, v0});
  vertices_.push_back({x1, y1, 0, 1, colour, 0, u1, v1});
  vertices_.push_back({x0, y1, 0, 1, colour, 0, u0, v1});
  commands_.back().count = 4;
}
bool GpuHud::position(const uint16_t* pointer, int& x, int& y) const {
  if (!target_) return false;
  const auto address = reinterpret_cast<uintptr_t>(pointer),
             base = reinterpret_cast<uintptr_t>(target_);
  if (address < base || address - base >= uint64_t(pitch_) * height_ || ((address - base) & 1))
    return false;
  const auto offset = address - base;
  y = int(offset / pitch_);
  x = int((offset % pitch_) / 2);
  return x < width_;
}
bool GpuHud::clip_stroke_strip(const StrokeVertex *strip, size_t strip_count, const StrokeClip &clip,
                               uint32_t argb, StrokeBatch &batch) {
    if (strip_count < 3)
        return true;
    const auto to_vertex = [&](const StrokeVertex &value) {
        const uint32_t alpha = uint32_t(std::lround(std::clamp(value.alpha, 0.f, 255.f)));
        return platform::TLVertex{std::clamp(value.x, clip.left, clip.right),
                                  std::clamp(value.y, clip.top, clip.bottom),
                                  0,
                                  1,
                                  (argb & 0xffffffu) | (alpha << 24),
                                  0,
                                  0,
                                  0};
    };
    // Most HUD strokes fit wholly inside their clip; retain their original strip and avoid
    // per-triangle clipping and fan splitting in that common case.
    if (std::all_of(strip, strip + strip_count, [&](const auto &value) {
            return value.x >= clip.left && value.x <= clip.right && value.y >= clip.top &&
                   value.y <= clip.bottom;
        })) {
        const uint64_t expanded = uint64_t(strip_count - 2) * 3;
        if (batch.command_count >= batch.command_budget ||
            expanded > batch.vertex_budget - batch.expanded_vertices) {
            return false;
        }
        const unsigned first = static_cast<unsigned>(batch.vertices.size());
        if (!batch.measure_only) {
            batch.vertices.reserve(batch.vertices.size() + strip_count);
            for (size_t i = 0; i < strip_count; ++i)
                batch.vertices.push_back(to_vertex(strip[i]));
            batch.commands.push_back(
                {platform::Primitive::kStrip, first, static_cast<unsigned>(strip_count)});
        }
        ++batch.command_count;
        batch.expanded_vertices += expanded;
        return true;
    }

    const auto outcode = [&](const StrokeVertex &value) -> unsigned {
        unsigned code = 0;
        if (value.x < clip.left)
            code |= 1u;
        if (value.x > clip.right)
            code |= 2u;
        if (value.y < clip.top)
            code |= 4u;
        if (value.y > clip.bottom)
            code |= 8u;
        return code;
    };
    const float bounds[]{clip.left, clip.right, clip.top, clip.bottom};

    // DrawState has no scissor; clip each triangle on fixed stack buffers (a triangle clipped
    // against 4 half-planes produces at most 7 vertices) and emit surviving convex polygons as
    // separate kFan commands to avoid 6x degenerate-join vertex blowup.
    for (size_t triangle = 2; triangle < strip_count; ++triangle) {
        StrokeVertex buffer_a[8];
        StrokeVertex buffer_b[8];
        buffer_a[0] = strip[triangle - 2];
        buffer_a[1] = strip[triangle - 1];
        buffer_a[2] = strip[triangle];
        if (triangle & 1)
            std::swap(buffer_a[0], buffer_a[1]);

        const unsigned c0 = outcode(buffer_a[0]);
        const unsigned c1 = outcode(buffer_a[1]);
        const unsigned c2 = outcode(buffer_a[2]);
        if (c0 & c1 & c2)
            continue;  // Trivial reject: all three vertices outside one clip edge.

        StrokeVertex *in = buffer_a;
        StrokeVertex *out = buffer_b;
        size_t count = 3;
        const unsigned any_outside = c0 | c1 | c2;
        if (any_outside != 0) {
            for (int plane = 0; plane < 4 && count >= 3; ++plane) {
                if ((any_outside & (1u << plane)) == 0)
                    continue;
                const bool horizontal = plane < 2;
                const bool min_edge = (plane & 1) == 0;
                const float bound = bounds[plane];
                const auto distance = [&](const StrokeVertex &v) {
                    const float coordinate = horizontal ? v.x : v.y;
                    return min_edge ? coordinate - bound : bound - coordinate;
                };
                size_t out_count = 0;
                StrokeVertex previous = in[count - 1];
                float previous_distance = distance(previous);
                for (size_t i = 0; i < count; ++i) {
                    const StrokeVertex &current = in[i];
                    const float current_distance = distance(current);
                    if ((previous_distance >= 0.f) != (current_distance >= 0.f)) {
                        const float denom = previous_distance - current_distance;
                        const float fraction = denom != 0.f ? previous_distance / denom : 0.f;
                        StrokeVertex intersection{
                            previous.x + (current.x - previous.x) * fraction,
                            previous.y + (current.y - previous.y) * fraction,
                            previous.alpha + (current.alpha - previous.alpha) * fraction};
                        if (horizontal)
                            intersection.x = bound;
                        else
                            intersection.y = bound;
                        if (out_count < 8)
                            out[out_count++] = intersection;
                    }
                    if (current_distance >= 0.f && out_count < 8)
                        out[out_count++] = current;
                    previous = current;
                    previous_distance = current_distance;
                }
                std::swap(in, out);
                count = out_count;
            }
            if (count < 3)
                continue;
        }

        platform::TLVertex polygon[8];
        size_t poly_count = 0;
        for (size_t i = 0; i < count; ++i) {
            const platform::TLVertex v = to_vertex(in[i]);
            if (poly_count > 0 && polygon[poly_count - 1].sx == v.sx &&
                polygon[poly_count - 1].sy == v.sy &&
                polygon[poly_count - 1].diffuse == v.diffuse) {
                continue;
            }
            polygon[poly_count++] = v;
        }
        if (poly_count > 1 && polygon[poly_count - 1].sx == polygon[0].sx &&
            polygon[poly_count - 1].sy == polygon[0].sy &&
            polygon[poly_count - 1].diffuse == polygon[0].diffuse) {
            --poly_count;
        }
        if (poly_count < 3)
            continue;

        double double_area = 0.0;
        for (size_t i = 1; i + 1 < poly_count; ++i) {
            const double ax = double(polygon[i].sx) - double(polygon[0].sx);
            const double ay = double(polygon[i].sy) - double(polygon[0].sy);
            const double bx = double(polygon[i + 1].sx) - double(polygon[0].sx);
            const double by = double(polygon[i + 1].sy) - double(polygon[0].sy);
            double_area += std::abs(ax * by - ay * bx);
        }
        if (!(double_area > 0.0))
            continue;

        const uint64_t expanded = uint64_t(poly_count - 2) * 3;
        if (batch.command_count >= batch.command_budget ||
            expanded > batch.vertex_budget - batch.expanded_vertices) {
            return false;
        }
        const unsigned first = static_cast<unsigned>(batch.vertices.size());
        if (!batch.measure_only) {
            for (size_t i = 0; i < poly_count; ++i)
                batch.vertices.push_back(polygon[i]);
            batch.commands.push_back(
                {platform::Primitive::kFan, first, static_cast<unsigned>(poly_count)});
        }
        ++batch.command_count;
        batch.expanded_vertices += expanded;
    }
    return true;
}
void GpuHud::prepare_stroke_scratch() {
    // Admission bounds are checked before resizing. Reserve once at the frame
    // boundary so exact budget measurement never allocates per GPU stroke.
    const size_t max_points = size_t(kMaxFrameStrokeVertices / 6) + 1;
    for (auto *values : {&stroke_scratch_.dir_x, &stroke_scratch_.dir_y,
                         &stroke_scratch_.miter_x, &stroke_scratch_.miter_y})
        values->reserve(max_points);
    for (auto *values : {&stroke_scratch_.core_pos, &stroke_scratch_.core_neg,
                         &stroke_scratch_.outer_pos, &stroke_scratch_.outer_neg})
        values->reserve(max_points);
    stroke_scratch_.samples.reserve(kMaxCircleSegments);
    stroke_scratch_.strip.reserve(std::max((max_points * 2 + 1) * 2,
                                          size_t(kMaxCircleSegments + 1) * 2));
}
GpuHud::StrokeBatch GpuHud::make_stroke_batch() const {
    StrokeBatch batch;
    batch.vertex_budget = frame_stroke_vertices_ < kMaxFrameStrokeVertices
                              ? kMaxFrameStrokeVertices - frame_stroke_vertices_
                              : 0;
    batch.command_budget = frame_stroke_commands_ < kMaxFrameStrokeCommands
                               ? kMaxFrameStrokeCommands - frame_stroke_commands_
                               : 0;
    batch.measure_only = use_gpu_screen_2d();
    return batch;
}
bool GpuHud::measure_unclipped_stroke(uint64_t vertices, uint64_t commands, StrokeBatch &batch) {
    // Whole reference strips bypass per-triangle clipping, even for degenerate
    // triangles. These are the SAME expanded-vertex and command charges as that
    // branch of clip_stroke_strip, not the GPU instance/draw counts.
    if (vertices > batch.vertex_budget || commands > batch.command_budget)
        return false;
    batch.expanded_vertices = vertices;
    batch.command_count = commands;
    return true;
}
void GpuHud::commit_stroke_batch(const StrokeBatch &batch) {
    if (batch.commands.empty())
        return;
    auto cpu_reason = cc::geometry::CpuReason::none;
    if (renderer_.geometry_mode() != cc::geometry::Mode::legacy)
        cpu_reason = cc::geometry::CpuReason::screen_2d_canvas_stroke;
    const unsigned base = static_cast<unsigned>(vertices_.size());
    vertices_.insert(vertices_.end(), batch.vertices.begin(), batch.vertices.end());
    for (const auto &cmd : batch.commands) {
        commands_.push_back({-1, base + cmd.first, cmd.count, cmd.primitive, false,
                             platform::TextureFilter::kDefault, -1,
                             cpu_reason});
    }
    frame_stroke_vertices_ += batch.expanded_vertices;
    frame_stroke_commands_ += batch.commands.size();
}
bool GpuHud::geometry_bounds(uint16_t colour, const int32_t *clip, int64_t pixel_bounds[4],
                             float bounds[4]) const {
    const auto &target = zrndr::target2d();
    if (!target_ || shadow_layer_ || observation_only_ || menu_mode_ ||
        target.base != reinterpret_cast<const uint8_t *>(target_) || target.format != 6 ||
        target.width != uint32_t(width_) || target.height != uint32_t(height_) ||
        target.pitch != uint32_t(pitch_) || colour == 0xf81f)
        return false;
    int64_t left = 0, top = 0, right = width_, bottom = height_;
    if (clip) {
        left = std::max<int64_t>(left, clip[0]);
        top = std::max<int64_t>(top, clip[1]);
        // Clips include their last pixel; widen before adding so INT32_MAX is safe.
        right = std::min<int64_t>(right, int64_t(clip[2]) + 1);
        bottom = std::min<int64_t>(bottom, int64_t(clip[3]) + 1);
    }
    if (left >= right || top >= bottom)
        return false;
    pixel_bounds[0] = left;
    pixel_bounds[1] = top;
    pixel_bounds[2] = right - 1;
    pixel_bounds[3] = bottom - 1;
    bounds[0] = float(left);
    bounds[1] = float(top);
    bounds[2] = float(right);
    bounds[3] = float(bottom);
    return true;
}
bool GpuHud::line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t colour,
                  const int32_t *clip, int32_t dash) {
    // Keep the original longer-axis dash phase in the pixel path until it can be reproduced
    // exactly.
    if (dash != 0 || (x0 == x1 && y0 == y1))
        return false;
    // Bound coordinate conversion and mesh work for malformed inputs, independent of native loops.
    if (x0 < -32768 || x0 > 32768 || y0 < -32768 || y0 > 32768 || x1 < -32768 || x1 > 32768 ||
        y1 < -32768 || y1 > 32768)
        return false;
    int64_t pixel_bounds[4];
    float bounds[4];
    if (!geometry_bounds(colour, clip, pixel_bounds, bounds))
        return false;
    // Reject lines whose inclusive native pixel bbox misses the inclusive clip/target intersection
    // so outer feathers cannot leak into the border on native no-op draws.
    const int64_t min_x = std::min<int64_t>(x0, x1);
    const int64_t max_x = std::max<int64_t>(x0, x1);
    const int64_t min_y = std::min<int64_t>(y0, y1);
    const int64_t max_y = std::max<int64_t>(y0, y1);
    if (max_x < pixel_bounds[0] || min_x > pixel_bounds[2] || max_y < pixel_bounds[1] ||
        min_y > pixel_bounds[3])
        return false;
    if (frame_stroke_vertices_ >= kMaxFrameStrokeVertices ||
        frame_stroke_commands_ >= kMaxFrameStrokeCommands)
        return false;
    FloatScope scope;
    // #1156: where the ends really lie between whole canvas pixels.
    const zrndr::DrawOffset &offset = zrndr::draw_offset();
    const float from_x = float(x0) + offset.x, from_y = float(y0) + offset.y;
    const float delta_x = float(x1) + offset.end_x - from_x;
    const float delta_y = float(y1) + offset.end_y - from_y;
    const float length = std::sqrt(delta_x * delta_x + delta_y * delta_y);
    constexpr float kShortestLine = 1e-3f;  // a shorter one has no usable direction
    if (length < kShortestLine)
        return false;
    const float direction_x = delta_x / length, direction_y = delta_y / length;
    // Native endpoints cover whole pixels, so the centreline extends half a pixel at each end.
    const float start_x = from_x + .5f - direction_x * .5f;
    const float start_y = from_y + .5f - direction_y * .5f;
    const float core_length = length + 1.f, feather = output_pixel_width_;
    const auto corner = [&](float along, float across, float alpha) {
        return StrokeVertex{start_x + direction_x * along - direction_y * across,
                            start_y + direction_y * along + direction_x * across, alpha};
    };
    const StrokeVertex core[]{corner(0, .5f, 255), corner(core_length, .5f, 255),
                              corner(core_length, -.5f, 255), corner(0, -.5f, 255)};
    const StrokeVertex outer[]{
        corner(-feather, .5f + feather, 0), corner(core_length + feather, .5f + feather, 0),
        corner(core_length + feather, -.5f - feather, 0), corner(-feather, -.5f - feather, 0)};
    const StrokeClip stroke_clip{bounds[0], bounds[1], bounds[2], bounds[3]};
    const uint32_t packed = rgb565::to_rgba8(colour);
    const uint32_t argb = (packed & 0xff00ff00) | (packed & 255) << 16 | (packed >> 16 & 255);
    StrokeBatch batch = make_stroke_batch();
    const auto inside = [&](const StrokeVertex &v) {
        return v.x >= stroke_clip.left && v.x <= stroke_clip.right &&
               v.y >= stroke_clip.top && v.y <= stroke_clip.bottom;
    };
    const bool unclipped = batch.measure_only && std::all_of(std::begin(core), std::end(core), inside) &&
                           std::all_of(std::begin(outer), std::end(outer), inside);
    if (unclipped) {
        // Four core strip vertices and ten closed feather strip vertices.
        if (!measure_unclipped_stroke(30, 2, batch))
            return false;
    } else {
        if (!clip_stroke_strip({core[0], core[3], core[1], core[2]}, stroke_clip, argb, batch) ||
            batch.command_count == 0)
            return false;
        StrokeVertex edge[10];
        for (int i = 0; i <= 4; ++i) {
            edge[2 * i] = core[i % 4];
            edge[2 * i + 1] = outer[i % 4];
        }
        if (!clip_stroke_strip(edge, stroke_clip, argb, batch))
            return false;
    }
    if (use_gpu_screen_2d()) {
        cc::geometry::Screen2DRecord record{};
        record.data0[0] = float(x0) + 0.5f;
        record.data0[1] = float(y0) + 0.5f;
        record.data0[2] = float(x1) + 0.5f;
        record.data0[3] = float(y1) + 0.5f;
        record.data2[0] = feather;
        record.data2[1] = direction_x;
        record.data2[2] = direction_y;
        record.data2[3] = length;
        record.segment_count = 1;
        record.diffuse = argb;
        record.specular = 0u;
        record.kind_flags = static_cast<uint32_t>(cc::geometry::Screen2DKind::stroke_segment) |
                            cc::geometry::kScreen2DStrokeStartCap |
                            cc::geometry::kScreen2DStrokeEndCap;
        if (unclipped)
            record.kind_flags |= cc::geometry::kScreen2DStrokeUnclipped;
        const cc::geometry::Screen2DClip gpu_clip{true,
                                                  static_cast<int32_t>(pixel_bounds[0]),
                                                  static_cast<int32_t>(pixel_bounds[1]),
                                                  static_cast<int32_t>(pixel_bounds[2]) + 1,
                                                  static_cast<int32_t>(pixel_bounds[3]) + 1};
        append_screen_2d(record, cc::geometry::CpuReason::screen_2d_canvas_stroke, gpu_clip);
        frame_stroke_vertices_ += batch.expanded_vertices;
        frame_stroke_commands_ += batch.command_count;
        ++lines_;
        ++frame_stats_.lines;
        ++observed_draws_;
        return true;
    }
    commit_stroke_batch(batch);
    ++lines_;
    ++frame_stats_.lines;
    ++observed_draws_;
    return true;
}
bool GpuHud::line_list(const int32_t *points, int32_t count, const int32_t *clip, uint16_t colour) {
    if (!points || count <= 1 || !clip)
        return false;
    int64_t pixel_bounds[4];
    float bounds[4];
    if (!geometry_bounds(colour, clip, pixel_bounds, bounds))
        return false;
    if (frame_stroke_vertices_ >= kMaxFrameStrokeVertices ||
        frame_stroke_commands_ >= kMaxFrameStrokeCommands)
        return false;
    const uint64_t min_core_expanded = uint64_t(count) * 6;
    if (min_core_expanded > kMaxFrameStrokeVertices - frame_stroke_vertices_)
        return false;
    // Preflight every point and segment: any point outside the native clip or target, or any
    // zero-length segment, declines the whole polyline so per-segment line16_clipped hooks run
    // unchanged. Both open and closed (first == last) polylines are supported when all miters
    // remain non-acute and non-folding.
    for (int32_t i = 0; i <= count; ++i) {
        const int32_t px = points[2 * i];
        const int32_t py = points[2 * i + 1];
        if (px < -32768 || px > 32768 || py < -32768 || py > 32768)
            return false;
        if (px < pixel_bounds[0] || px > pixel_bounds[2] || py < pixel_bounds[1] ||
            py > pixel_bounds[3])
            return false;
    }
    const bool closed = points[0] == points[2 * count] && points[1] == points[2 * count + 1];
    for (int32_t i = 0; i < count; ++i) {
        if (points[2 * i] == points[2 * (i + 1)] && points[2 * i + 1] == points[2 * (i + 1) + 1])
            return false;
    }

    FloatScope scope;
    const size_t segment_count = static_cast<size_t>(count);
    const size_t vertex_count = segment_count + 1;
    auto &dir_x = stroke_scratch_.dir_x, &dir_y = stroke_scratch_.dir_y;
    auto &miter_x_values = stroke_scratch_.miter_x, &miter_y_values = stroke_scratch_.miter_y;
    dir_x.resize(segment_count);
    dir_y.resize(segment_count);
    miter_x_values.assign(vertex_count, 0.f);
    miter_y_values.assign(vertex_count, 0.f);
    for (size_t i = 0; i < segment_count; ++i) {
        const float dx = float(points[2 * (i + 1)]) - float(points[2 * i]);
        const float dy = float(points[2 * (i + 1) + 1]) - float(points[2 * i + 1]);
        const float length = std::sqrt(dx * dx + dy * dy);
        dir_x[i] = dx / length;
        dir_y[i] = dy / length;
    }

    const float feather = output_pixel_width_;
    const float half_core = 0.5f;
    const float half_outer = 0.5f + feather;
    auto &core_pos = stroke_scratch_.core_pos, &core_neg = stroke_scratch_.core_neg;
    auto &outer_pos = stroke_scratch_.outer_pos, &outer_neg = stroke_scratch_.outer_neg;
    core_pos.resize(vertex_count);
    core_neg.resize(vertex_count);
    outer_pos.resize(vertex_count);
    outer_neg.resize(vertex_count);

    const auto compute_miter = [&](size_t prev_seg, size_t next_seg, size_t pt_idx) -> bool {
        const float dot = dir_x[prev_seg] * dir_x[next_seg] + dir_y[prev_seg] * dir_y[next_seg];
        // Decline turns sharper than 90 degrees so miters stay bounded and non-spiky.
        if (dot < -1e-4f)
            return false;
        const float inv_denom = 1.f / (1.f + dot);
        const float miter_x = (-dir_y[prev_seg] - dir_y[next_seg]) * inv_denom;
        const float miter_y = (dir_x[prev_seg] + dir_x[next_seg]) * inv_denom;
        const float cx = float(points[2 * pt_idx]) + 0.5f;
        const float cy = float(points[2 * pt_idx + 1]) + 0.5f;
        miter_x_values[pt_idx] = miter_x;
        miter_y_values[pt_idx] = miter_y;
        core_pos[pt_idx] = {cx + miter_x * half_core, cy + miter_y * half_core, 255};
        core_neg[pt_idx] = {cx - miter_x * half_core, cy - miter_y * half_core, 255};
        outer_pos[pt_idx] = {cx + miter_x * half_outer, cy + miter_y * half_outer, 0};
        outer_neg[pt_idx] = {cx - miter_x * half_outer, cy - miter_y * half_outer, 0};
        return true;
    };

    // For open polylines, cap only the first and last endpoints; for closed polylines, join the
    // incoming last segment and outgoing first segment with a miter and reuse the exact seam
    // vertices at closure with no end caps.
    if (closed) {
        if (!compute_miter(segment_count - 1, 0, 0))
            return false;
    } else {
        const float cx = float(points[0]) + 0.5f;
        const float cy = float(points[1]) + 0.5f;
        const float dx = dir_x[0], dy = dir_y[0];
        const float nx = -dy, ny = dx;
        core_pos[0] = {cx - dx * half_core + nx * half_core, cy - dy * half_core + ny * half_core,
                       255};
        core_neg[0] = {cx - dx * half_core - nx * half_core, cy - dy * half_core - ny * half_core,
                       255};
        outer_pos[0] = {cx - dx * half_outer + nx * half_outer,
                        cy - dy * half_outer + ny * half_outer, 0};
        outer_neg[0] = {cx - dx * half_outer - nx * half_outer,
                        cy - dy * half_outer - ny * half_outer, 0};
    }
    for (size_t j = 1; j < segment_count; ++j) {
        if (!compute_miter(j - 1, j, j))
            return false;
    }
    if (closed) {
        const size_t last = segment_count;
        miter_x_values[last] = miter_x_values[0];
        miter_y_values[last] = miter_y_values[0];
        core_pos[last] = core_pos[0];
        core_neg[last] = core_neg[0];
        outer_pos[last] = outer_pos[0];
        outer_neg[last] = outer_neg[0];
    } else {
        const size_t last = segment_count;
        const float cx = float(points[2 * last]) + 0.5f;
        const float cy = float(points[2 * last + 1]) + 0.5f;
        const float dx = dir_x[last - 1], dy = dir_y[last - 1];
        const float nx = -dy, ny = dx;
        core_pos[last] = {cx + dx * half_core + nx * half_core,
                          cy + dy * half_core + ny * half_core, 255};
        core_neg[last] = {cx + dx * half_core - nx * half_core,
                          cy + dy * half_core - ny * half_core, 255};
        outer_pos[last] = {cx + dx * half_outer + nx * half_outer,
                           cy + dy * half_outer + ny * half_outer, 0};
        outer_neg[last] = {cx + dx * half_outer - nx * half_outer,
                           cy + dy * half_outer - ny * half_outer, 0};
    }

    // Verify every segment retains strictly positive forward extent on both sides (core and
    // outer feather) so short segments between turns never fold over themselves.
    for (size_t i = 0; i < segment_count; ++i) {
        const float dx = dir_x[i], dy = dir_y[i];
        const float core_pos_span = (core_pos[i + 1].x - core_pos[i].x) * dx +
                                    (core_pos[i + 1].y - core_pos[i].y) * dy;
        const float core_neg_span = (core_neg[i + 1].x - core_neg[i].x) * dx +
                                    (core_neg[i + 1].y - core_neg[i].y) * dy;
        const float outer_pos_span = (outer_pos[i + 1].x - outer_pos[i].x) * dx +
                                     (outer_pos[i + 1].y - outer_pos[i].y) * dy;
        const float outer_neg_span = (outer_neg[i + 1].x - outer_neg[i].x) * dx +
                                     (outer_neg[i + 1].y - outer_neg[i].y) * dy;
        if (core_pos_span <= 1e-4f || core_neg_span <= 1e-4f || outer_pos_span <= 1e-4f ||
            outer_neg_span <= 1e-4f)
            return false;
    }

    const StrokeClip stroke_clip{bounds[0], bounds[1], bounds[2], bounds[3]};
    const uint32_t packed = rgb565::to_rgba8(colour);
    const uint32_t argb = (packed & 0xff00ff00) | (packed & 255) << 16 | (packed >> 16 & 255);
    StrokeBatch batch = make_stroke_batch();
    const auto inside = [&](const StrokeVertex &v) {
        return v.x >= stroke_clip.left && v.x <= stroke_clip.right &&
               v.y >= stroke_clip.top && v.y <= stroke_clip.bottom;
    };
    const bool unclipped = batch.measure_only &&
        std::all_of(core_pos.begin(), core_pos.end(), inside) &&
        std::all_of(core_neg.begin(), core_neg.end(), inside) &&
        std::all_of(outer_pos.begin(), outer_pos.end(), inside) &&
        std::all_of(outer_neg.begin(), outer_neg.end(), inside);
    if (unclipped) {
        const uint64_t expanded = closed ? 18 * (vertex_count - 1) : 18 * vertex_count - 6;
        if (!measure_unclipped_stroke(expanded, closed ? 3 : 2, batch))
            return false;
    } else {
        auto &core_strip = stroke_scratch_.strip;
        core_strip.clear();
        core_strip.reserve(vertex_count * 2);
        for (size_t j = 0; j < vertex_count; ++j) {
            core_strip.push_back(core_pos[j]);
            core_strip.push_back(core_neg[j]);
        }
        if (!clip_stroke_strip(core_strip, stroke_clip, argb, batch) || batch.command_count == 0)
            return false;
        if (closed) {
            // Closed polylines have no end caps: emit separate closed positive-side and negative-side
            // feather strips, each closing with its exact first vertex pair reused at segment_count.
            auto &pos_feather = stroke_scratch_.strip;
            pos_feather.clear();
            pos_feather.reserve(vertex_count * 2);
            for (size_t j = 0; j < vertex_count; ++j) {
                pos_feather.push_back(core_pos[j]);
                pos_feather.push_back(outer_pos[j]);
            }
            if (!clip_stroke_strip(pos_feather, stroke_clip, argb, batch))
                return false;
            auto &neg_feather = stroke_scratch_.strip;
            neg_feather.clear();
            neg_feather.reserve(vertex_count * 2);
            for (size_t j = 0; j < vertex_count; ++j) {
                neg_feather.push_back(core_neg[j]);
                neg_feather.push_back(outer_neg[j]);
            }
            if (!clip_stroke_strip(neg_feather, stroke_clip, argb, batch))
                return false;
        } else {
            auto &edge = stroke_scratch_.strip;
            edge.clear();
            edge.reserve((vertex_count * 2 + 1) * 2);
            for (size_t j = 0; j < vertex_count; ++j) {
                edge.push_back(core_pos[j]);
                edge.push_back(outer_pos[j]);
            }
            for (size_t j = vertex_count; j-- > 0;) {
                edge.push_back(core_neg[j]);
                edge.push_back(outer_neg[j]);
            }
            edge.push_back(core_pos[0]);
            edge.push_back(outer_pos[0]);
            if (!clip_stroke_strip(edge, stroke_clip, argb, batch))
                return false;
        }
    }
    if (use_gpu_screen_2d()) {
        const cc::geometry::Screen2DClip gpu_clip{true,
                                                  static_cast<int32_t>(pixel_bounds[0]),
                                                  static_cast<int32_t>(pixel_bounds[1]),
                                                  static_cast<int32_t>(pixel_bounds[2]) + 1,
                                                  static_cast<int32_t>(pixel_bounds[3]) + 1};
        for (size_t i = 0; i < segment_count; ++i) {
            const float c0x = float(points[2 * i]) + 0.5f;
            const float c0y = float(points[2 * i + 1]) + 0.5f;
            const float c1x = float(points[2 * (i + 1)]) + 0.5f;
            const float c1y = float(points[2 * (i + 1) + 1]) + 0.5f;
            const float m0x = miter_x_values[i];
            const float m0y = miter_y_values[i];
            const float m1x = miter_x_values[i + 1];
            const float m1y = miter_y_values[i + 1];
            // Reference order is whole core, positive feathers, end cap,
            // reversed negative feathers, start cap. Instances group these per
            // segment instead. Nonadjacent self-crossings can therefore differ
            // in UNORM blend rounding; the real-backend crossing fixture reports it.
            uint32_t flags = static_cast<uint32_t>(cc::geometry::Screen2DKind::stroke_segment);
            if (unclipped)
                flags |= cc::geometry::kScreen2DStrokeUnclipped;
            if (closed)
                flags |= cc::geometry::kScreen2DStrokeClosed;
            if (!closed && i == 0)
                flags |= cc::geometry::kScreen2DStrokeStartCap;
            if (!closed && i + 1 == segment_count)
                flags |= cc::geometry::kScreen2DStrokeEndCap;
            cc::geometry::Screen2DRecord record{};
            record.data0[0] = c0x;
            record.data0[1] = c0y;
            record.data0[2] = c1x;
            record.data0[3] = c1y;
            record.data1[0] = m0x;
            record.data1[1] = m0y;
            record.data1[2] = m1x;
            record.data1[3] = m1y;
            record.data2[0] = feather;
            record.data2[1] = dir_x[i];
            record.data2[2] = dir_y[i];
            record.segment_count = static_cast<uint32_t>(segment_count - i);
            record.diffuse = argb;
            record.specular = 0u;
            record.kind_flags = flags;
            append_screen_2d(record, cc::geometry::CpuReason::screen_2d_canvas_stroke, gpu_clip);
        }
        frame_stroke_vertices_ += batch.expanded_vertices;
        frame_stroke_commands_ += batch.command_count;
        lines_ += uint64_t(count);
        frame_stats_.lines += uint64_t(count);
        observed_draws_ += uint64_t(count);
        return true;
    }
    commit_stroke_batch(batch);
    lines_ += uint64_t(count);
    frame_stats_.lines += uint64_t(count);
    observed_draws_ += uint64_t(count);
    return true;
}
bool GpuHud::circle(int32_t cx, int32_t cy, int32_t radius, uint16_t colour, const int32_t *clip) {
    if (radius <= 0 || radius > 8192 || cx < -32768 || cx > 32768 || cy < -32768 || cy > 32768)
        return false;
    int64_t pixel_bounds[4];
    float bounds[4];
    if (!geometry_bounds(colour, clip, pixel_bounds, bounds))
        return false;
    // Reject circles whose inclusive native pixel bbox misses the inclusive clip/target
    // intersection so outer feathers cannot leak into the border on native no-op draws.
    const int64_t min_x = int64_t(cx) - int64_t(radius);
    const int64_t max_x = int64_t(cx) + int64_t(radius);
    const int64_t min_y = int64_t(cy) - int64_t(radius);
    const int64_t max_y = int64_t(cy) + int64_t(radius);
    if (max_x < pixel_bounds[0] || min_x > pixel_bounds[2] || max_y < pixel_bounds[1] ||
        min_y > pixel_bounds[3])
        return false;
    if (frame_stroke_vertices_ >= kMaxFrameStrokeVertices ||
        frame_stroke_commands_ >= kMaxFrameStrokeCommands)
        return false;
    FloatScope scope;
    constexpr double circumference_per_radius = 6.2831853071795864769;
    constexpr int kMinCircleSegments = 16;
    constexpr int kCircleSegmentMultiple = 4;
    const float feather = output_pixel_width_, inner = float(radius) - .5f;
    const float outer = float(radius) + .5f, feather_outer = outer + feather;
    // An arc step sqrt(.4 * radius * physical_pixel) bounds chord error to about .05 output pixels.
    const double arc_step = std::sqrt(.4 * double(feather_outer) * double(feather));
    const double needed = std::ceil(circumference_per_radius * double(feather_outer) / arc_step);
    if (!std::isfinite(needed) || needed > kMaxCircleSegments)
        return false;
    const int raw_segments = std::max(kMinCircleSegments, int(needed));
    // Round up to a multiple of 4 so cardinal angles (0, pi/2, pi, 3*pi/2) are sampled exactly,
    // preserving symmetric horizontal and vertical extrema without increasing chord error.
    const int segments =
        ((raw_segments + kCircleSegmentMultiple - 1) / kCircleSegmentMultiple) *
        kCircleSegmentMultiple;
    const StrokeClip stroke_clip{bounds[0], bounds[1], bounds[2], bounds[3]};
    const zrndr::DrawOffset &offset = zrndr::draw_offset();  // #1156
    const float center_x = float(cx) + offset.x + .5f, center_y = float(cy) + offset.y + .5f;
    const bool wholly_inside = center_x - feather_outer >= stroke_clip.left &&
                               center_x + feather_outer <= stroke_clip.right &&
                               center_y - feather_outer >= stroke_clip.top &&
                               center_y + feather_outer <= stroke_clip.bottom;
    if (wholly_inside) {
        const uint64_t total_expanded = uint64_t(segments) * 18;
        if (total_expanded > kMaxFrameStrokeVertices - frame_stroke_vertices_ ||
            3 > kMaxFrameStrokeCommands - frame_stroke_commands_) {
            return false;
        }
    }
    auto &samples = stroke_scratch_.samples;
    samples.resize(static_cast<size_t>(segments));
    for (int i = 0; i < segments; ++i) {
        const double angle = circumference_per_radius * double(i) / double(segments);
        samples[static_cast<size_t>(i)] = {float(std::cos(angle)), float(std::sin(angle))};
    }
    const uint32_t packed = rgb565::to_rgba8(colour);
    const uint32_t argb = (packed & 0xff00ff00) | (packed & 255) << 16 | (packed >> 16 & 255);
    auto &strip = stroke_scratch_.strip;
    strip.clear();
    strip.reserve(size_t(segments + 1) * 2);
    StrokeBatch batch = make_stroke_batch();
    const auto ring = [&](float inner_radius, float outer_radius, float inner_alpha,
                          float outer_alpha) {
        strip.clear();
        for (int i = 0; i < segments; ++i) {
            const auto &sample = samples[static_cast<size_t>(i)];
            strip.push_back({center_x + sample.cos_a * inner_radius,
                             center_y + sample.sin_a * inner_radius, inner_alpha});
            strip.push_back({center_x + sample.cos_a * outer_radius,
                             center_y + sample.sin_a * outer_radius, outer_alpha});
        }
        // Reuse the first pair exactly to close the seam; all three rings share the same arc
        // samples.
        const auto first_inner = strip[0], first_outer = strip[1];
        strip.push_back(first_inner);
        strip.push_back(first_outer);
        return clip_stroke_strip(strip, stroke_clip, argb, batch);
    };
    const bool unclipped = batch.measure_only && wholly_inside;
    if (unclipped) {
        if (!measure_unclipped_stroke(uint64_t(segments) * 18, 3, batch))
            return false;
    } else {
        if (!ring(inner, outer, 255, 255) || batch.command_count == 0)
            return false;
        if (!ring(std::max(0.f, inner - feather), inner, 0, 255))
            return false;
        if (!ring(outer, feather_outer, 255, 0))
            return false;
    }
    if (use_gpu_screen_2d()) {
        const cc::geometry::Screen2DClip gpu_clip{true,
            static_cast<int32_t>(pixel_bounds[0]), static_cast<int32_t>(pixel_bounds[1]),
            static_cast<int32_t>(pixel_bounds[2]) + 1, static_cast<int32_t>(pixel_bounds[3]) + 1};
        for (uint32_t ring_index = 0; ring_index < 3; ++ring_index) {
            for (int i = 0; i < segments; ++i) {
                const auto &sample = samples[static_cast<size_t>(i)];
                const auto &next = samples[static_cast<size_t>((i + 1) % segments)];
                cc::geometry::Screen2DRecord record{};
                record.data0[0] = center_x;
                record.data0[1] = center_y;
                record.data0[2] = float(radius);
                record.data0[3] = feather;
                record.data1[0] = sample.cos_a;
                record.data1[1] = sample.sin_a;
                record.data1[2] = next.cos_a;
                record.data1[3] = next.sin_a;
                record.data2[0] = float(ring_index);
                record.diffuse = argb;
                record.kind_flags = static_cast<uint32_t>(cc::geometry::Screen2DKind::stroke_circle);
                if (unclipped)
                    record.kind_flags |= cc::geometry::kScreen2DStrokeUnclipped;
                if (ring_index == 0 && i == 0)
                    record.kind_flags |= cc::geometry::kScreen2DCircleStart;
                record.segment_count = static_cast<uint32_t>(segments);
                append_screen_2d(record, cc::geometry::CpuReason::screen_2d_canvas_stroke, gpu_clip);
            }
        }
        frame_stroke_vertices_ += batch.expanded_vertices;
        frame_stroke_commands_ += batch.command_count;
        ++circles_;
        ++frame_stats_.circles;
        ++observed_draws_;
        return true;
    }
    commit_stroke_batch(batch);
    ++circles_;
    ++frame_stats_.circles;
    ++observed_draws_;
    return true;
}
void GpuHud::pixel(const uint16_t* destination, uint16_t colour) {
  int x, y;
  if ((shadow_layer_ && !observation_only_) || !position(destination, x, y)) return;
  if (zrndr::target2d().format != 6) {
    framebuffer_write(target_, "RGB555 target");
    return;
  }
  if (!menu_mode_ && colour == 0xf81f) {
    framebuffer_write(target_, "layer erase");
    return;
  }
  menu_foreground_seen_ = true;
  ++observed_draws_;
  if (observation_only_) return;
  FloatScope scope;
  const uint32_t packed = rgb565::to_rgba8(colour);
  const uint32_t argb = (packed & 0xff00ff00) | (packed & 255) << 16 | (packed >> 16 & 255);
  if (use_gpu_screen_2d()) {
    cc::geometry::Screen2DRecord record{};
    record.data0[0] = float(x);
    record.data0[1] = float(y);
    record.data0[2] = float(x + 1);
    record.data0[3] = float(y + 1);
    record.data1[0] = 0.f;
    record.data1[1] = 1.f;
    record.diffuse = argb;
    record.specular = 0u;
    record.kind_flags = static_cast<uint32_t>(cc::geometry::Screen2DKind::rect);
    append_screen_2d(record, cc::geometry::CpuReason::screen_2d_canvas_stroke, {});
    ++points_;
    ++frame_stats_.points;
    return;
  }
  // Each native pixel covers one logical pixel, including after noninteger
  // scaling. Hardware points cover one physical pixel and leave dotted lines.
  const platform::TLVertex upper_left{float(x), float(y), 0, 1, argb, 0, 0, 0};
  if (!commands_.empty() && commands_.back().primitive == platform::Primitive::kStrip) {
    const auto last = vertices_.back();
    vertices_.push_back(last);
    vertices_.push_back(upper_left);
    vertices_.push_back(upper_left);
    commands_.back().count += 3;
  } else {
    auto cpu_reason = cc::geometry::CpuReason::none;
    if (renderer_.geometry_mode() != cc::geometry::Mode::legacy)
      cpu_reason = cc::geometry::CpuReason::screen_2d_canvas_stroke;
    append(upper_left, -1, platform::Primitive::kStrip, false, platform::TextureFilter::kDefault,
           cpu_reason);
  }
  vertices_.push_back({float(x + 1), float(y), 0, 1, argb, 0, 0, 0});
  vertices_.push_back({float(x), float(y + 1), 0, 1, argb, 0, 0, 0});
  vertices_.push_back({float(x + 1), float(y + 1), 0, 1, argb, 0, 0, 0});
  commands_.back().count += 3;
  ++points_;
  ++frame_stats_.points;
}
void GpuHud::span(const uint16_t* destination, uint32_t count, uint16_t colour) {
  int x, y;
  if ((shadow_layer_ && !observation_only_) || !position(destination, x, y) || !count) return;
  if (zrndr::target2d().format != 6) {
    framebuffer_write(target_, "RGB555 target");
    return;
  }
  if (count > unsigned(width_ - x)) {
    if (observation_only_ || menu_mode_) {
      framebuffer_write(target_, "span crosses target bounds");
      return;
    }
    throw std::runtime_error("GPU HUD span crosses target bounds");
  }
  if (!menu_mode_ && colour == 0xf81f) {
    framebuffer_write(target_, "layer erase");
    return;
  }
  menu_foreground_seen_ = true;
  ++observed_draws_;
  if (observation_only_) return;
  FloatScope scope;
  const uint32_t packed = rgb565::to_rgba8(colour);
  const uint32_t argb = (packed & 0xff00ff00) | (packed & 255) << 16 | (packed >> 16 & 255);
  rectangle(float(x), float(y), float(x) + count, float(y + 1), argb);
  ++spans_;
  ++frame_stats_.spans;
}
namespace {
// How many bytes one pixel takes: a palette index, or a 16-bit colour.
size_t source_pixel_bytes(const zimg::Texture& source) { return source.palette ? 1 : 2; }
// How many palette colours a pixel can use. An index is one byte, and palettes are allocated with
// 256 entries, so a file that claims more must not make us read past them.
size_t used_palette_entries(const zimg::Texture& source) {
  return std::min<size_t>(source.palette_count, 256);
}
bool rows_match(const std::vector<uint8_t>& saved, const void* plane, size_t row_bytes,
                size_t stride_bytes, size_t rows) {
  if (saved.size() != row_bytes * rows) return false;
  const auto* now = static_cast<const uint8_t*>(plane);
  for (size_t row = 0; row < rows; ++row)
    if (std::memcmp(saved.data() + row * row_bytes, now + row * stride_bytes, row_bytes) != 0)
      return false;
  return true;
}
void copy_rows(std::vector<uint8_t>& saved, const void* plane, size_t row_bytes,
               size_t stride_bytes, size_t rows) {
  saved.resize(row_bytes * rows);
  const auto* now = static_cast<const uint8_t*>(plane);
  for (size_t row = 0; row < rows; ++row)
    std::memcpy(saved.data() + row * row_bytes, now + row * stride_bytes, row_bytes);
}
}  // namespace
GpuHud::SourceSnapshot* GpuHud::unchanged_source(const zimg::Texture* source, uint16_t key,
                                                 bool want_identity) {
  const auto found = source_snapshots_.find(source);
  if (found == source_snapshots_.end()) return nullptr;
  SourceSnapshot& saved = found->second;
  const bool same_settings = saved.width == source->width && saved.height == source->height &&
                             saved.key == key && saved.flags == source->flags &&
                             saved.menu_mode == menu_mode_ &&
                             saved.alpha.empty() == !source->alpha &&
                             saved.palette.empty() == !source->palette;
  if (!same_settings || (want_identity && !saved.has_identity)) return nullptr;
  if (source->palette && !std::equal(saved.palette.begin(), saved.palette.end(), source->palette,
                                     source->palette + used_palette_entries(*source)))
    return nullptr;
  const size_t width = source->width, stride = source->width_again, rows = source->height;
  if (source->alpha && !rows_match(saved.alpha, source->alpha, width, stride, rows))
    return nullptr;
  const size_t pixel_bytes = source_pixel_bytes(*source);
  const bool same_pixels = rows_match(saved.pixels, source->pixels, width * pixel_bytes,
                                      stride * pixel_bytes, rows);
  return same_pixels ? &saved : nullptr;
}
GpuHud::SourceSnapshot& GpuHud::remember_source(const zimg::Texture* source, uint16_t key,
                                                bool has_identity, uint64_t identity) {
  // Filled completely before it replaces the old one, so running out of memory half way can't
  // leave old pixels next to a new identity.
  SourceSnapshot saved;
  saved.width = source->width;
  saved.height = source->height;
  saved.key = key;
  saved.flags = source->flags;
  saved.menu_mode = menu_mode_;
  saved.has_identity = has_identity;
  saved.identity = identity;
  const size_t width = source->width, stride = source->width_again, rows = source->height;
  const size_t pixel_bytes = source_pixel_bytes(*source);
  copy_rows(saved.pixels, source->pixels, width * pixel_bytes, stride * pixel_bytes, rows);
  if (source->alpha) copy_rows(saved.alpha, source->alpha, width, stride, rows);
  if (source->palette)
    saved.palette.assign(source->palette, source->palette + used_palette_entries(*source));
  return source_snapshots_[source] = std::move(saved);
}
bool GpuHud::read_source(const zimg::Texture* source, uint16_t key, bool want_identity,
                         SourceReading& reading) {
  ++source_reads_;
  std::vector<uint16_t> normalized;
  if (want_identity) normalized.resize(size_t(source->width) * source->height);
  uint64_t& hash = reading.hash;
  hash = 0xcbf29ce484222325ULL;
  fold(hash, source->width);
  fold(hash, source->height);
  auto cached = sources_.find(source);
  const platform::HudImage* cached_img =
      (cached != sources_.end() &&
       cached->second.image->width == static_cast<uint32_t>(source->width) &&
       cached->second.image->height == static_cast<uint32_t>(source->height))
          ? cached->second.image.get()
          : nullptr;
  bool cached_pixels_match = (cached_img != nullptr);
  std::shared_ptr<platform::HudImage>& image = reading.image;
  if (!cached_pixels_match) {
    image = std::make_shared<platform::HudImage>();
    image->width = source->width;
    image->height = source->height;
    image->pixels.resize(size_t(source->width) * source->height);
  }
  for (int row = 0; row < source->height; ++row)
    for (int column = 0; column < source->width; ++column) {
      const size_t at = size_t(row) * source->width_again + column,
                   into = size_t(row) * source->width + column;
      unsigned index = 0;
      if (source->palette) index = static_cast<const uint8_t*>(source->pixels)[at];
      if (source->palette && index >= unsigned(source->palette_count)) {
        if (menu_mode_) {
          framebuffer_write(target_, "invalid image palette");
          return false;
        }
        throw std::runtime_error("GPU HUD palette index is invalid");
      }
      const uint16_t pixel = source->palette ? source->palette[index]
                                             : static_cast<const uint16_t*>(source->pixels)[at];
      unsigned alpha = source->alpha ? source->alpha[at] : 255;
      if (!source->alpha && (source->flags & zimg::kAlpha) &&
          (source->palette ? index : pixel) == key)
        alpha = 0;
      if (want_identity) normalized[into] = alpha ? pixel : 0;
      fold(hash, uint32_t(pixel) | alpha << 16);
      if (alpha <= 3)
        alpha = 0;
      else if (alpha >= 252)
        alpha = 255;
      if (!menu_mode_ && pixel == 0xf81f && alpha == 255) {
        framebuffer_write(target_, "unkeyed layer erase");
        return false;
      }
      const uint32_t converted = rgb565::to_premultiplied_rgba8(pixel, alpha);
      if (cached_pixels_match) {
        if (cached_img->pixels[into] != converted) {
          cached_pixels_match = false;
          image = std::make_shared<platform::HudImage>();
          image->width = source->width;
          image->height = source->height;
          image->pixels.resize(size_t(source->width) * source->height);
          std::copy_n(cached_img->pixels.data(), into, image->pixels.data());
          image->pixels[into] = converted;
        }
      } else {
        image->pixels[into] = converted;
      }
    }
  if (want_identity)
    reading.identity = platform::hud_identity(source->width, source->height, normalized);
  return true;
}
void GpuHud::image(const zimg::Texture* source, int32_t x, int32_t y, uint16_t key,
                   const zrndr::BlitRect* crop) {
  if ((shadow_layer_ && !observation_only_) || !target_ ||
      zrndr::target2d().base != reinterpret_cast<const uint8_t*>(target_))
    return;
  if (zrndr::target2d().format != 6) {
    framebuffer_write(target_, "RGB555 target");
    return;
  }
  if (!source || !source->pixels || source->width <= 0 || source->height <= 0 ||
      source->width > 2048 || source->height > 2048 || source->width_again < source->width ||
      (source->palette && source->palette_count <= 0)) {
    if (observation_only_ || menu_mode_ || menu_presentation_.active) {
      framebuffer_write(target_, "unsupported image");
      return;
    }
    throw std::runtime_error("Unsupported native GPU HUD image");
  }
  int64_t left = crop ? crop->left : 0, top = crop ? crop->top : 0;
  int64_t right = crop ? crop->right : source->width, bottom = crop ? crop->bottom : source->height;
  int64_t destination_x = x, destination_y = y;
  destination_x += std::max<int64_t>(0, -left);
  destination_y += std::max<int64_t>(0, -top);
  left = std::max<int64_t>(0, left);
  top = std::max<int64_t>(0, top);
  right = std::min<int64_t>(source->width, right);
  bottom = std::min<int64_t>(source->height, bottom);
  if (destination_x < 0) left -= destination_x, destination_x = 0;
  if (destination_y < 0) top -= destination_y, destination_y = 0;
  right = std::min(right, left + width_ - destination_x);
  bottom = std::min(bottom, top + height_ - destination_y);
  if (right <= left || bottom <= top) return;
  if (menu_mode_) {
    const zimg::Texture* bg_source = zrndr::menu_background_source();
    if (bg_source && source == bg_source) {
      if (menu_foreground_seen_) {
        record_shadow_reason("late menu background");
        return;
      }
      if (skip_menu_background_source_) {
        if (source->palette || source->alpha || (source->flags & zimg::kAlpha)) {
          record_shadow_reason("invalid menu background source");
          return;
        }
        ++menu_background_skipped_;
        ++observed_draws_;
        ++frame_stats_.images;
        return;
      }
    } else {
      menu_foreground_seen_ = true;
    }
  }
  // HD menu stage D (gpu_hud_menu_sprites.cpp): menu text and sprites from
  // output-resolution sources. Returns false for images it leaves to this path.
  if (menu_presentation_.active && !observation_only_ &&
      draw_menu_sprite(source, key, destination_x, destination_y, left, top, right, bottom))
    return;
  if (observation_only_) {
    // Only the visible crop is checked, and no text is rasterised or cached: observation
    // must stay cheap because it runs for every menu blit.
    FloatScope observation_scope;
    for (int64_t row = top; row < bottom; ++row)
      for (int64_t column = left; column < right; ++column) {
        const size_t at = size_t(row) * source->width_again + size_t(column);
        unsigned index = source->palette ? static_cast<const uint8_t*>(source->pixels)[at] : 0;
        if (source->palette && index >= unsigned(source->palette_count)) {
          framebuffer_write(target_, "invalid image palette");
          return;
        }
        const uint16_t pixel = source->palette ? source->palette[index]
                                               : static_cast<const uint16_t*>(source->pixels)[at];
        unsigned alpha = source->alpha ? source->alpha[at] : 255;
        if (!source->alpha && (source->flags & zimg::kAlpha) &&
            (source->palette ? index : pixel) == key)
          alpha = 0;
        if (alpha <= 3)
          alpha = 0;
        else if (alpha >= 252)
          alpha = 255;
        if (pixel == 0xf81f && alpha == 255) {
          framebuffer_write(target_, "unkeyed layer erase");
          return;
        }
      }
    ++observed_draws_;
    ++frame_stats_.images;
    return;
  }
  FloatScope scope;
  const bool mission = !menu_mode_;
  const bool check_artwork = mission && !artwork_.empty();
  const bool pack_lookup = mission && !packs_ready_.empty();
  const bool want_identity = check_artwork || (mission && has_pack_legacy_);
  SourceSnapshot* snapshot = unchanged_source(source, key, want_identity);
  SourceReading reading;
  const bool was_read = snapshot == nullptr;
  if (was_read) {
    if (!read_source(source, key, want_identity, reading)) return;
    snapshot = &remember_source(source, key, want_identity, reading.identity);
  }
  const uint64_t identity = want_identity ? snapshot->identity : 0;
  std::shared_ptr<const platform::HudImage> selected;
  const auto enhanced = (!menu_mode_ && options_.text)
                            ? ztwod::host().hud_text_image(source, density_, key)
                            : nullptr;
  const bool is_hd_text = enhanced != nullptr;
  if (is_hd_text) {
      selected = std::move(enhanced);
      ++text_hits_;
      ++frame_stats_.text_hits;
  } else if (check_artwork) {
      if (auto found = artwork_.find(identity); found != artwork_.end()) {
          selected = found->second;
          ++hits_;
      }
  }
  // Pack replacements come after enhanced text and the standalone roots, and
  // only in a mission frame: the pack loop runs named then legacy per pack, in
  // pack order, matching the native lookup name from the host's side table
  // against the catalogue and the native pixels' identity against legacy.
  // The returned shared_ptr is copied, never cached into sources_ (that cache
  // is the native image only), so repeated draws in one frame reuse it.
  if (!selected && pack_lookup) {
    if (auto pack_image = lookup_pack_artwork(source, identity))
      selected = std::move(pack_image);
  }
  if (!selected && !snapshot->image) {
    // Unchanged, but until now other artwork stood in for it, so its conversion was not kept.
    if (!was_read && !read_source(source, key, false, reading)) return;
    // No new image means read_source found the converted pixels already in sources_. A different
    // hash still gets its own copy, as before: the original colours differ even though the
    // converted ones match.
    if (!reading.image && sources_.at(source).hash != reading.hash)
      reading.image = std::make_shared<platform::HudImage>(*sources_.at(source).image);
    if (reading.image) sources_[source] = {reading.hash, std::move(reading.image)};
    snapshot->image = sources_.at(source).image;
  }
  if (!selected) selected = snapshot->image;
  int handle = -1;
  if (menu_mode_) {
    try {
      handle = texture(selected);
    } catch (...) {
      record_shadow_reason("texture allocation failed");
      return;
    }
  } else {
      handle = is_hd_text ? text_texture(source, selected) : texture(selected);
  }
  const float du = (selected->u1 - selected->u0) / source->width,
              dv = (selected->v1 - selected->v0) / source->height;
  // #1156: where the image really lies between whole canvas pixels.
  const zrndr::DrawOffset& offset = zrndr::draw_offset();
  const float drawn_left = float(destination_x) + offset.x;
  const float drawn_top = float(destination_y) + offset.y;
  rectangle(drawn_left, drawn_top, drawn_left + float(right - left),
            drawn_top + float(bottom - top), 0xffffffffu, handle,
            selected->u0 + left * du, selected->v0 + top * dv, selected->u0 + right * du,
            selected->v0 + bottom * dv);
  ++images_;
  ++frame_stats_.images;
}
}  // namespace sdlfe
