#pragma once

#include <SDL3/SDL.h>

#include "camera_history.hpp"
#include "temporal_model_history.hpp"
#include "frontend/sdl/log.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

namespace mw34::temporal {

enum class TemporalDrawPath : std::uint8_t {
  cpu_tl = 0,
  native_gpu = 1,
  prepared_gpu_rigid = 2,
  prepared_gpu_skinned = 3,
  cockpit_original = 4,
  count = 5,
};

inline const char *temporal_draw_path_name(TemporalDrawPath path) noexcept {
  switch (path) {
  case TemporalDrawPath::cpu_tl:
    return "cpu_tl";
  case TemporalDrawPath::native_gpu:
    return "native_gpu";
  case TemporalDrawPath::prepared_gpu_rigid:
    return "prepared_gpu_rigid";
  case TemporalDrawPath::prepared_gpu_skinned:
    return "prepared_gpu_skinned";
  case TemporalDrawPath::cockpit_original:
    return "cockpit_original";
  case TemporalDrawPath::count:
    break;
  }
  return "cpu_tl";
}

enum class TemporalKeyReason : std::uint8_t {
  no_lifetime = 0,
  blended = 1,
  morphing = 2,
  overlay = 3,
  cycling = 4,
  height = 5,
  wrong_view = 6,
  ambiguous = 7,
  no_previous_pose = 8,
  history_frame_mismatch = 9,
  static_scenery = 10,
  eligible_key = 11,
  count = 12,
};

inline const char *temporal_key_reason_name(TemporalKeyReason reason) noexcept {
  switch (reason) {
  case TemporalKeyReason::no_lifetime:
    return "no_lifetime";
  case TemporalKeyReason::blended:
    return "blended";
  case TemporalKeyReason::morphing:
    return "morphing";
  case TemporalKeyReason::overlay:
    return "overlay";
  case TemporalKeyReason::cycling:
    return "cycling";
  case TemporalKeyReason::height:
    return "height";
  case TemporalKeyReason::wrong_view:
    return "wrong_view";
  case TemporalKeyReason::ambiguous:
    return "ambiguous";
  case TemporalKeyReason::no_previous_pose:
    return "no_previous_pose";
  case TemporalKeyReason::history_frame_mismatch:
    return "history_frame_mismatch";
  case TemporalKeyReason::static_scenery:
    return "static";
  case TemporalKeyReason::eligible_key:
    return "eligible_key";
  case TemporalKeyReason::count:
    break;
  }
  return "no_lifetime";
}

inline std::array<char, 32> copy_temporal_diag_name(const char *name) noexcept {
  std::array<char, 32> out{};
  if (!name)
    return out;
  std::size_t len = 0;
  while (len + 1 < out.size()) {
    const unsigned char ch = static_cast<unsigned char>(name[len]);
    if (ch == 0u || ch < 32u || ch > 126u)
      break;
    out[len++] = static_cast<char>(ch);
  }
  out[len] = '\0';
  return out;
}

// Per-draw diagnostic sidecar stored optionally on Scene only when
// MW34_TEMPORAL_DUMP is enabled, leaving sizeof(vk::Draw) unchanged.
struct TemporalDrawDiag {
  TemporalDrawPath path{TemporalDrawPath::cpu_tl};
  TemporalKeyReason producer_reason{TemporalKeyReason::no_lifetime};
  bool has_producer_reason{false};
  std::uintptr_t model_ptr{};
  std::uintptr_t node_ptr{};
  std::uint64_t geometry_key{};
  std::uint32_t logical_draws{1};
  std::array<char, 32> node_name{};
  std::array<char, 32> source_asset{};
};

struct TemporalGroupedModelDiag {
  std::string node_name;
  std::string source_asset;
  unsigned view_role{};
  std::uintptr_t model_ptr{};
  std::uintptr_t node_ptr{};
  std::uint64_t geometry_key{};
  TemporalDrawPath path{TemporalDrawPath::cpu_tl};
  TemporalKeyReason reason{TemporalKeyReason::no_lifetime};
  std::uint64_t draws{};
  std::uint64_t logical_draws{};
  std::optional<ModelObjectKey> object_key;
  std::optional<ModelObjectKey> previous_candidate_key;
};

struct TemporalFrameDiagnostics {
  static constexpr std::size_t kPathCount = std::size_t(TemporalDrawPath::count);
  static constexpr std::size_t kReasonCount = std::size_t(TemporalKeyReason::count);
  // A live packed mission can submit thousands of distinct static ranges
  // before the player. Keep the bound above that workload so those ranges
  // cannot crowd the moving model's attribution out of the diagnostic.
  static constexpr std::size_t kMaxGroups = 4096u;

  std::uint64_t scene_flushes{};
  std::uint64_t total_draws{};
  std::uint64_t total_logical_draws{};
  std::array<std::uint64_t, kPathCount> path_draws{};
  std::array<std::uint64_t, kReasonCount> reason_draws{};
  std::array<std::array<std::uint64_t, kPathCount>, 2> view_path_draws{};
  std::array<std::array<std::uint64_t, kReasonCount>, 2> view_reason_draws{};
  std::uint64_t dropped_groups{};

  using GroupKey = std::tuple<unsigned, std::uintptr_t, std::string, std::uintptr_t,
                              std::uint64_t, TemporalDrawPath, TemporalKeyReason>;
  std::map<GroupKey, TemporalGroupedModelDiag> groups;

  void reset() noexcept {
    scene_flushes = 0;
    total_draws = 0;
    total_logical_draws = 0;
    path_draws.fill(0);
    reason_draws.fill(0);
    view_path_draws[0].fill(0);
    view_path_draws[1].fill(0);
    view_reason_draws[0].fill(0);
    view_reason_draws[1].fill(0);
    dropped_groups = 0;
    groups.clear();
  }

  void record(unsigned view_role, TemporalDrawPath path, TemporalKeyReason reason,
              std::uintptr_t model_ptr, std::uintptr_t node_ptr, std::uint64_t geometry_key,
              std::string_view node_name, std::uint32_t logical_draws = 1u,
              std::string_view source_asset = {}, const ModelObjectKey *object_key = nullptr,
              const ModelObjectKey *previous_candidate_key = nullptr) {
    const std::size_t path_index = std::size_t(path);
    const std::size_t reason_index = std::size_t(reason);
    const std::uint64_t logical = logical_draws ? std::uint64_t(logical_draws) : 1ULL;
    ++total_draws;
    total_logical_draws += logical;
    if (path_index < kPathCount)
      ++path_draws[path_index];
    if (reason_index < kReasonCount)
      ++reason_draws[reason_index];
    if (view_role < 2u) {
      if (path_index < kPathCount)
        ++view_path_draws[view_role][path_index];
      if (reason_index < kReasonCount)
        ++view_reason_draws[view_role][reason_index];
    }

    // Group non-empty named/model/geometry draws (and also unnamed draws by path+reason)
    // up to a fixed cap so diagnostics stay strictly bounded.
    std::string name_str(node_name);
    const GroupKey key{view_role, node_ptr, name_str, model_ptr, geometry_key, path, reason};
    auto it = groups.find(key);
    if (it != groups.end()) {
      ++it->second.draws;
      it->second.logical_draws += logical;
      return;
    }
    if (groups.size() >= kMaxGroups) {
      ++dropped_groups;
      return;
    }
    TemporalGroupedModelDiag entry{};
    entry.node_name = std::move(name_str);
    entry.source_asset = source_asset;
    entry.view_role = view_role;
    entry.model_ptr = model_ptr;
    entry.node_ptr = node_ptr;
    entry.geometry_key = geometry_key;
    entry.path = path;
    entry.reason = reason;
    entry.draws = 1;
    entry.logical_draws = logical;
    if (object_key)
      entry.object_key = *object_key;
    if (previous_candidate_key)
      entry.previous_candidate_key = *previous_candidate_key;
    groups.emplace(key, std::move(entry));
  }
};

// Why a pixel has no trusted motion, by the codes in temporal_motion.comp.
// Code 0 is real motion and not a fallback.
inline constexpr std::array<const char *, 7> kFallbackReasonNames{
    "real",       "unknown_owner",  "depth_mismatch", "object_history",
    "projection", "no_camera_pair", "unusable_depth"};

struct TemporalDumpViewRequest {
  std::uint64_t frame{};
  unsigned view_role{}; // 0 = main (owner 128), 1 = zoom (owner 255)
  unsigned width{};
  unsigned height{};
  const Pair *pair{};
  const std::vector<float> *depth{};
  const std::vector<std::array<float, 2>> *motion{};
  const std::vector<std::uint8_t> *validity{};
  const std::vector<std::uint8_t> *owner_mask{};
  const TemporalFrameDiagnostics *frame_diagnostics{};
  const std::vector<std::array<float, 2>> *fsr_motion{};
  const std::vector<std::uint8_t> *fsr_reactive{};
  const std::vector<std::uint8_t> *fallback_reason{};
  bool reset_required{};
};

struct TemporalDumpStats {
  unsigned valid_pixels{};
  unsigned valid_static_pixels{};
  unsigned valid_object_pixels{};
  unsigned invalid_no_owner_pixels{};
  unsigned invalid_no_owner_zero_depth_pixels{};
  unsigned invalid_no_owner_with_depth_pixels{};
  unsigned invalid_other_view_pixels{};
  unsigned invalid_unknown_owner_pixels{};
  unsigned invalid_history_pixels{};
  unsigned invalid_computation_pixels{};
  std::uint64_t owner_0{};
  std::uint64_t owner_32{};
  std::uint64_t owner_64{};
  std::uint64_t owner_128{};
  std::uint64_t owner_192{};
  std::uint64_t owner_255{};
  std::uint64_t owner_other{};
  double valid_percent{};
  double motion_mean{};
  double motion_max{};
  std::array<std::uint64_t, kFallbackReasonNames.size()> fallback_pixels{};
};

namespace dump_detail {

inline std::string json_escape(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (char c : input) {
    switch (c) {
    case '\\':
      out += "\\\\";
      break;
    case '"':
      out += "\\\"";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      out.push_back(c);
      break;
    }
  }
  return out;
}

inline std::string json_number(double value) {
  if (!std::isfinite(value))
    return "0";
  char buf[64]{};
  const auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), value);
  if (ec != std::errc{})
    return "0";
  return std::string(buf, ptr);
}

inline void write_binary_file(const std::filesystem::path &path, const void *data,
                              std::size_t byte_count) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out)
    throw std::runtime_error("Temporal dump failed to open binary file: " + path.string());
  if (byte_count > 0) {
    out.write(static_cast<const char *>(data), static_cast<std::streamsize>(byte_count));
    if (!out)
      throw std::runtime_error("Temporal dump failed to write binary file: " + path.string());
  }
  out.flush();
  out.close();
  if (!out)
    throw std::runtime_error("Temporal dump failed to close binary file: " + path.string());
}

inline void write_text_file(const std::filesystem::path &path, std::string_view text) {
  write_binary_file(path, text.data(), text.size());
}

inline void write_rgba_png(const std::filesystem::path &path, unsigned width, unsigned height,
                           std::vector<std::uint8_t> &rgba) {
  if (!width || !height ||
      width > static_cast<unsigned>((std::numeric_limits<int>::max)()) / 4u ||
      height > static_cast<unsigned>((std::numeric_limits<int>::max)()) ||
      rgba.size() != std::size_t(width) * height * 4u)
    throw std::runtime_error("Temporal dump PNG dimensions out of range: " + path.string());
  SDL_Surface *surface = SDL_CreateSurfaceFrom(int(width), int(height), SDL_PIXELFORMAT_RGBA32,
                                               rgba.data(), int(width * 4u));
  if (!surface)
    throw std::runtime_error("Temporal dump SDL_CreateSurfaceFrom failed for " + path.string() +
                             ": " + SDL_GetError());
  struct SurfaceGuard {
    SDL_Surface *s{};
    ~SurfaceGuard() {
      if (s)
        SDL_DestroySurface(s);
    }
  } guard{surface};
  const std::string path_str = path.string();
  if (!SDL_SavePNG(surface, path_str.c_str()))
    throw std::runtime_error("Temporal dump SDL_SavePNG failed for " + path_str + ": " +
                             SDL_GetError());
}

inline std::array<std::uint8_t, 3> hsv_to_rgb(float hue_deg, float sat, float val) noexcept {
  const float c = val * sat;
  const float h_prime = std::fmod(hue_deg, 360.0f) / 60.0f;
  const float x = c * (1.0f - std::fabs(std::fmod(h_prime, 2.0f) - 1.0f));
  float r = 0.0f, g = 0.0f, b = 0.0f;
  if (h_prime < 1.0f) {
    r = c;
    g = x;
  } else if (h_prime < 2.0f) {
    r = x;
    g = c;
  } else if (h_prime < 3.0f) {
    g = c;
    b = x;
  } else if (h_prime < 4.0f) {
    g = x;
    b = c;
  } else if (h_prime < 5.0f) {
    r = x;
    b = c;
  } else {
    r = c;
    b = x;
  }
  const float m = val - c;
  auto to_u8 = [](float ch) -> std::uint8_t {
    const float clamped = std::clamp(ch, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
  };
  return {to_u8(r + m), to_u8(g + m), to_u8(b + m)};
}

// Hue is the direction, brightness the length up to 16 pixels; black for none.
inline std::array<std::uint8_t, 3> motion_to_rgb(const std::array<float, 2> &motion) {
  const double length = std::hypot(double(motion[0]), double(motion[1]));
  if (!std::isfinite(length) || length <= 0.0)
    return {0u, 0u, 0u};
  double hue = std::atan2(double(motion[1]), double(motion[0])) * 180.0 / 3.14159265358979323846;
  if (hue < 0.0)
    hue += 360.0;
  return hsv_to_rgb(float(hue), 1.0f, float(std::clamp(length / 16.0, 0.0, 1.0)));
}

inline std::string json_hex_u64(std::uint64_t value) {
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(value));
  return std::string(buf);
}

inline std::string object_key_json(const ModelObjectKey &key) {
  return "{\"node\":\"" + json_hex_u64(key.node) +
         "\",\"life\":" + std::to_string(key.node_life) +
         ",\"serial\":" + std::to_string(key.node_serial) +
         ",\"source_revision\":" + std::to_string(key.source_revision) +
         ",\"load_epoch\":" + std::to_string(key.load_epoch) +
         ",\"geometry_hash\":\"" + json_hex_u64(key.geometry_hash) +
         "\",\"skin_key\":\"" + json_hex_u64(key.skin_key) +
         "\",\"sub_index\":" + std::to_string(key.sub_index) + "}";
}

inline void append_path_counts_json(
    std::string &json, const std::array<std::uint64_t, TemporalFrameDiagnostics::kPathCount> &arr) {
  json += "{";
  for (std::size_t i = 0; i < arr.size(); ++i) {
    if (i)
      json += ", ";
    json += "\"" + std::string(temporal_draw_path_name(TemporalDrawPath(i))) + "\": " +
            std::to_string(arr[i]);
  }
  json += "}";
}

inline void append_reason_counts_json(
    std::string &json,
    const std::array<std::uint64_t, TemporalFrameDiagnostics::kReasonCount> &arr) {
  json += "{";
  for (std::size_t i = 0; i < arr.size(); ++i) {
    if (i)
      json += ", ";
    json += "\"" + std::string(temporal_key_reason_name(TemporalKeyReason(i))) + "\": " +
            std::to_string(arr[i]);
  }
  json += "}";
}

inline std::string build_plane_json(const TemporalDumpViewRequest &req, const char *view_name,
                                    const char *plane_name, const char *format,
                                    const char *source_format, const char *view_isolation,
                                    const char *motion_convention, const TemporalDumpStats &stats) {
  const auto &snap = *req.pair->current;
  const std::size_t total_pixels = std::size_t(req.width) * req.height;
  const bool include_draw_diag =
      req.frame_diagnostics != nullptr && std::strcmp(plane_name, "validity") == 0;
  std::string json;
  json.reserve(include_draw_diag ? 4096 : 1024);
  json += "{\n";
  json += "  \"frame\": " + std::to_string(req.frame) + ",\n";
  json += "  \"view\": \"" + json_escape(view_name) + "\",\n";
  json += "  \"plane\": \"" + json_escape(plane_name) + "\",\n";
  json += "  \"width\": " + std::to_string(req.width) + ",\n";
  json += "  \"height\": " + std::to_string(req.height) + ",\n";
  json += "  \"format\": \"" + json_escape(format) + "\",\n";
  json += "  \"source_format\": \"" + json_escape(source_format) + "\",\n";
  json += "  \"byte_order\": \"little_endian\",\n";
  json += "  \"depth_convention\": \"reversed_near_over_z_near_1_inf_0\",\n";
  json += "  \"depth_scope\": \"shared_composited_full_extent\",\n";
  json += "  \"view_isolation\": \"" + json_escape(view_isolation) + "\",\n";
  json += "  \"reset_required\": " + std::string(req.reset_required ? "true" : "false") + ",\n";
  json += "  \"fallback_pixels\": {";
  for (std::size_t reason = 1; reason < stats.fallback_pixels.size(); ++reason) {
    if (reason > 1)
      json += ", ";
    json += "\"" + std::string(kFallbackReasonNames[reason]) + "\": " +
            std::to_string(stats.fallback_pixels[reason]);
  }
  json += "},\n";
  if (motion_convention) {
    json += "  \"motion_convention\": \"" + json_escape(motion_convention) + "\",\n";
    json += "  \"motion_visual_clamp_px\": 16,\n";
  }
  json += "  \"jitter_x\": " + json_number(double(snap.jitter[0])) + ",\n";
  json += "  \"jitter_y\": " + json_number(double(snap.jitter[1])) + ",\n";
  json += "  \"jitter_phase\": " + std::to_string(snap.jitter_phase) + ",\n";
  json += "  \"jitter_phase_count\": " + std::to_string(snap.jitter_phase_count) + ",\n";
  json += std::string("  \"history_pair_valid\": ") + (req.pair->valid() ? "true" : "false") +
          ",\n";
  json += "  \"reset_reason\": \"" + json_escape(name(req.pair->reset)) + "\",\n";
  json += "  \"valid_pixels\": " + std::to_string(stats.valid_pixels) + ",\n";
  json += "  \"total_pixels\": " + std::to_string(total_pixels) + ",\n";
  json += "  \"motion_mean_px\": " + json_number(stats.motion_mean) + ",\n";
  json += "  \"motion_max_px\": " + json_number(stats.motion_max) + ",\n";
  json += "  \"pixel_ownership\": {\n";
  json += "    \"valid_static\": " + std::to_string(stats.valid_static_pixels) + ",\n";
  json += "    \"valid_object\": " + std::to_string(stats.valid_object_pixels) + ",\n";
  json += "    \"invalid_no_owner\": " + std::to_string(stats.invalid_no_owner_pixels) + ",\n";
  json += "    \"invalid_no_owner_zero_depth\": " +
          std::to_string(stats.invalid_no_owner_zero_depth_pixels) + ",\n";
  json += "    \"invalid_no_owner_with_depth\": " +
          std::to_string(stats.invalid_no_owner_with_depth_pixels) + ",\n";
  json += "    \"invalid_other_view\": " + std::to_string(stats.invalid_other_view_pixels) + ",\n";
  json += "    \"invalid_unknown_owner\": " + std::to_string(stats.invalid_unknown_owner_pixels) +
          ",\n";
  json += "    \"invalid_history\": " + std::to_string(stats.invalid_history_pixels) + ",\n";
  json += "    \"invalid_computation\": " + std::to_string(stats.invalid_computation_pixels) +
          ",\n";
  json += "    \"owner_bytes\": {\"0\": " + std::to_string(stats.owner_0) +
          ", \"32\": " + std::to_string(stats.owner_32) +
          ", \"64\": " + std::to_string(stats.owner_64) +
          ", \"128\": " + std::to_string(stats.owner_128) +
          ", \"192\": " + std::to_string(stats.owner_192) +
          ", \"255\": " + std::to_string(stats.owner_255) +
          ", \"other\": " + std::to_string(stats.owner_other) + "}\n";
  if (include_draw_diag) {
    const auto &diag = *req.frame_diagnostics;
    json += "  },\n";
    json += "  \"draw_diagnostics\": {\n";
    json += "    \"scene_flushes\": " + std::to_string(diag.scene_flushes) + ",\n";
    json += "    \"total_draws\": " + std::to_string(diag.total_draws) + ",\n";
    json += "    \"total_logical_draws\": " + std::to_string(diag.total_logical_draws) + ",\n";
    json += "    \"paths\": ";
    append_path_counts_json(json, diag.path_draws);
    json += ",\n";
    json += "    \"reasons\": ";
    append_reason_counts_json(json, diag.reason_draws);
    json += ",\n";
    json += "    \"view_paths\": ";
    append_path_counts_json(json, diag.view_path_draws[req.view_role]);
    json += ",\n";
    json += "    \"view_reasons\": ";
    append_reason_counts_json(json, diag.view_reason_draws[req.view_role]);
    json += ",\n";
    json += "    \"dropped_groups\": " + std::to_string(diag.dropped_groups) + ",\n";
    std::vector<const TemporalGroupedModelDiag *> sorted_groups;
    sorted_groups.reserve(diag.groups.size());
    for (const auto &[k, entry] : diag.groups)
      sorted_groups.push_back(&entry);
    std::sort(sorted_groups.begin(), sorted_groups.end(),
              [](const TemporalGroupedModelDiag *lhs, const TemporalGroupedModelDiag *rhs) {
                if (lhs->draws != rhs->draws)
                  return lhs->draws > rhs->draws;
                if (lhs->logical_draws != rhs->logical_draws)
                  return lhs->logical_draws > rhs->logical_draws;
                if (lhs->node_name != rhs->node_name)
                  return lhs->node_name < rhs->node_name;
                return lhs->model_ptr < rhs->model_ptr;
              });
    json += "    \"models\": [";
    for (std::size_t i = 0; i < sorted_groups.size(); ++i) {
      const auto &entry = *sorted_groups[i];
      if (i)
        json += ",";
      json += "\n      {\"node_name\": \"" + json_escape(entry.node_name) +
              "\", \"source_asset\": \"" + json_escape(entry.source_asset) +
              "\", \"view_role\": " + std::to_string(entry.view_role) +
              ", \"model_ptr\": \"" + json_hex_u64(std::uint64_t(entry.model_ptr)) +
              "\", \"node_ptr\": \"" + json_hex_u64(std::uint64_t(entry.node_ptr)) +
              "\", \"geometry_key\": \"" + json_hex_u64(entry.geometry_key) +
              "\", \"path\": \"" + json_escape(temporal_draw_path_name(entry.path)) +
              "\", \"reason\": \"" + json_escape(temporal_key_reason_name(entry.reason)) +
              "\", \"draws\": " + std::to_string(entry.draws) +
              ", \"logical_draws\": " + std::to_string(entry.logical_draws);
      if (entry.object_key)
        json += ", \"object_key\": " + object_key_json(*entry.object_key);
      if (entry.previous_candidate_key)
        json += ", \"previous_candidate_key\": " + object_key_json(*entry.previous_candidate_key);
      json += "}";
    }
    if (!sorted_groups.empty())
      json += "\n    ";
    json += "]\n";
    json += "  }\n";
  } else {
    json += "  }\n";
  }
  json += "}\n";
  return json;
}

} // namespace dump_detail

inline TemporalDumpStats write_temporal_view_dump(const std::string &directory_override,
                                                  const TemporalDumpViewRequest &req) {
  static_assert(std::endian::native == std::endian::little,
                "Temporal dump raw float output requires little-endian host");
  if (!req.pair || !req.pair->current || !req.depth || !req.motion || !req.validity ||
      !req.owner_mask || !req.fsr_motion || !req.fsr_reactive || !req.fallback_reason)
    throw std::runtime_error("Temporal dump request is missing required buffers or snapshot");
  if (req.view_role > 1u)
    throw std::runtime_error("Temporal dump unsupported view role");
  if (!req.width || !req.height)
    throw std::runtime_error("Temporal dump has zero image extent");

  const std::size_t pixel_count = std::size_t(req.width) * req.height;
  if (req.depth->size() != pixel_count || req.motion->size() != pixel_count ||
      req.validity->size() != pixel_count || req.owner_mask->size() != pixel_count ||
      req.fsr_motion->size() != pixel_count || req.fsr_reactive->size() != pixel_count ||
      req.fallback_reason->size() != pixel_count)
    throw std::runtime_error("Temporal dump buffer size mismatch");

  std::error_code dir_ec;
  const std::filesystem::path output_dir =
      directory_override.empty() ? std::filesystem::current_path(dir_ec)
                                 : std::filesystem::path(directory_override);
  if (dir_ec)
    throw std::runtime_error("Temporal dump failed to resolve output directory: " +
                             dir_ec.message());
  if (!directory_override.empty()) {
    std::filesystem::create_directories(output_dir, dir_ec);
    if (dir_ec)
      throw std::runtime_error("Temporal dump failed to create directory " + output_dir.string() +
                               ": " + dir_ec.message());
  }
  if (!std::filesystem::is_directory(output_dir, dir_ec) || dir_ec)
    throw std::runtime_error("Temporal dump output path is not a directory: " +
                             output_dir.string());

  const char *view_name = req.view_role == 0u ? "main" : "zoom";
  const bool history_valid = req.pair->valid();

  std::vector<float> view_validity(pixel_count, 0.0f);
  std::vector<std::array<float, 2>> view_motion(pixel_count, {0.0f, 0.0f});
  std::vector<std::uint8_t> validity_rgba(pixel_count * 4u, 0u);
  std::vector<std::uint8_t> motion_rgba(pixel_count * 4u, 0u);
  std::vector<std::uint8_t> depth_rgba(pixel_count * 4u, 0u);
  std::vector<float> view_reactive(pixel_count, 0.0f);
  std::vector<std::array<float, 2>> view_fsr_motion(pixel_count, {0.0f, 0.0f});
  std::vector<std::uint8_t> reactive_rgba(pixel_count * 4u, 0u);
  std::vector<std::uint8_t> fsr_motion_rgba(pixel_count * 4u, 0u);

  constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
  TemporalDumpStats stats{};
  std::uint64_t valid_count = 0;
  double motion_sum = 0.0;
  double motion_max = 0.0;

  for (std::size_t i = 0; i < pixel_count; ++i) {
    const std::size_t rgba_idx = i * 4u;
    const std::uint8_t owner = (*req.owner_mask)[i];
    const float depth_val = (*req.depth)[i];
    switch (owner) {
    case 0u:
      ++stats.owner_0;
      break;
    case 32u:
      ++stats.owner_32;
      break;
    case 64u:
      ++stats.owner_64;
      break;
    case 128u:
      ++stats.owner_128;
      break;
    case 192u:
      ++stats.owner_192;
      break;
    case 255u:
      ++stats.owner_255;
      break;
    default:
      ++stats.owner_other;
      break;
    }

    const bool is_this_static = req.view_role == 0u ? (owner == 128u) : (owner == 255u);
    const bool is_this_object = req.view_role == 0u ? (owner == 64u) : (owner == 192u);
    const bool is_other_view =
        req.view_role == 0u ? (owner == 255u || owner == 192u || owner == 32u)
                            : (owner == 128u || owner == 64u);
    const bool owner_matches = is_this_static || is_this_object;
    // Surfaces without trusted motion: 32 in the zoom view, 0 everywhere else.
    const bool is_this_untrusted = req.view_role == 0u ? owner == 0u : owner == 32u;
    reactive_rgba[rgba_idx + 3u] = 255u;
    fsr_motion_rgba[rgba_idx + 3u] = 255u;
    if (owner_matches || is_this_untrusted) {
      const std::size_t reason = (*req.fallback_reason)[i];
      if (reason >= stats.fallback_pixels.size())
        throw std::runtime_error("Temporal dump found an unknown fallback reason");
      ++stats.fallback_pixels[reason];
      const std::uint8_t reactive = (*req.fsr_reactive)[i];
      const auto resolved_motion = (*req.fsr_motion)[i];
      view_reactive[i] = float(reactive) / 255.0f;
      view_fsr_motion[i] = resolved_motion;
      const auto motion_rgb = dump_detail::motion_to_rgb(resolved_motion);
      for (unsigned channel = 0; channel < 3u; ++channel) {
        reactive_rgba[rgba_idx + channel] = reactive;
        fsr_motion_rgba[rgba_idx + channel] = motion_rgb[channel];
      }
    }
    const bool pixel_valid = history_valid && ((*req.validity)[i] != 0u) && owner_matches;
    if (owner_matches) {
      if (!history_valid) {
        ++stats.invalid_history_pixels;
      } else if ((*req.validity)[i] != 0u) {
        if (is_this_static)
          ++stats.valid_static_pixels;
        else
          ++stats.valid_object_pixels;
      } else {
        ++stats.invalid_computation_pixels;
      }
    } else if (owner == 0u) {
      ++stats.invalid_no_owner_pixels;
      if (std::isfinite(depth_val) && depth_val > 0.0f)
        ++stats.invalid_no_owner_with_depth_pixels;
      else
        ++stats.invalid_no_owner_zero_depth_pixels;
    } else if (is_other_view) {
      ++stats.invalid_other_view_pixels;
    } else {
      ++stats.invalid_unknown_owner_pixels;
    }

    if (pixel_valid) {
      view_validity[i] = 1.0f;
      const auto mv = (*req.motion)[i];
      view_motion[i] = mv;
      ++valid_count;
      const double mag = std::hypot(double(mv[0]), double(mv[1]));
      if (std::isfinite(mag)) {
        motion_sum += mag;
        if (mag > motion_max)
          motion_max = mag;
      }
      validity_rgba[rgba_idx + 0u] = 255u;
      validity_rgba[rgba_idx + 1u] = 255u;
      validity_rgba[rgba_idx + 2u] = 255u;
      validity_rgba[rgba_idx + 3u] = 255u;

      if (std::isfinite(mv[0]) && std::isfinite(mv[1]) && std::isfinite(mag) && mag > 0.0) {
        double hue = std::atan2(double(mv[1]), double(mv[0])) * kRadToDeg;
        if (hue < 0.0)
          hue += 360.0;
        const float brightness = static_cast<float>(std::clamp(mag / 16.0, 0.0, 1.0));
        const auto rgb = dump_detail::hsv_to_rgb(static_cast<float>(hue), 1.0f, brightness);
        motion_rgba[rgba_idx + 0u] = rgb[0];
        motion_rgba[rgba_idx + 1u] = rgb[1];
        motion_rgba[rgba_idx + 2u] = rgb[2];
        motion_rgba[rgba_idx + 3u] = 255u;
      } else {
        motion_rgba[rgba_idx + 3u] = 255u;
      }
    } else {
      validity_rgba[rgba_idx + 3u] = 255u;
      motion_rgba[rgba_idx + 3u] = 255u;
    }

    const float clamped_depth = std::isfinite(depth_val) ? std::clamp(depth_val, 0.0f, 1.0f) : 0.0f;
    const auto depth_byte = static_cast<std::uint8_t>(std::lround(clamped_depth * 255.0f));
    depth_rgba[rgba_idx + 0u] = depth_byte;
    depth_rgba[rgba_idx + 1u] = depth_byte;
    depth_rgba[rgba_idx + 2u] = depth_byte;
    depth_rgba[rgba_idx + 3u] = 255u;
  }

  stats.valid_pixels = static_cast<unsigned>(valid_count);
  stats.valid_percent = pixel_count ? (100.0 * double(valid_count) / double(pixel_count)) : 0.0;
  stats.motion_mean = valid_count ? (motion_sum / double(valid_count)) : 0.0;
  stats.motion_max = valid_count ? motion_max : 0.0;

  const std::string stem =
      "temporal-" + std::to_string(req.frame) + "-" + std::string(view_name) + "-";

  // Validity plane (view-isolated via owner mask)
  dump_detail::write_rgba_png(output_dir / (stem + "validity.png"), req.width, req.height,
                              validity_rgba);
  dump_detail::write_binary_file(output_dir / (stem + "validity.bin"), view_validity.data(),
                                 view_validity.size() * sizeof(float));
  dump_detail::write_text_file(
      output_dir / (stem + "validity.json"),
      dump_detail::build_plane_json(req, view_name, "validity", "R32_SFLOAT", "VK_FORMAT_R8_UNORM",
                                    "owner_mask_filtered", nullptr, stats));

  // Motion plane (view-isolated via owner mask)
  dump_detail::write_rgba_png(output_dir / (stem + "motion.png"), req.width, req.height,
                              motion_rgba);
  dump_detail::write_binary_file(output_dir / (stem + "motion.bin"), view_motion.data(),
                                 view_motion.size() * sizeof(std::array<float, 2>));
  dump_detail::write_text_file(
      output_dir / (stem + "motion.json"),
      dump_detail::build_plane_json(
          req, view_name, "motion", "RG32_SFLOAT", "VK_FORMAT_R32G32_SFLOAT", "owner_mask_filtered",
          "prev_minus_curr_unjittered_internal_pixels_x_right_y_down", stats));

  // Depth plane (shared composited full-extent internal image)
  dump_detail::write_rgba_png(output_dir / (stem + "depth.png"), req.width, req.height, depth_rgba);
  dump_detail::write_binary_file(output_dir / (stem + "depth.bin"), req.depth->data(),
                                 req.depth->size() * sizeof(float));
  dump_detail::write_text_file(
      output_dir / (stem + "depth.json"),
      dump_detail::build_plane_json(req, view_name, "depth", "R32_SFLOAT", "VK_FORMAT_R32_SFLOAT",
                                    "shared_composited_full_extent", nullptr, stats));

  // Resolved upscaler inputs, fallbacks included (view-isolated by owner role)
  dump_detail::write_rgba_png(output_dir / (stem + "reactive.png"), req.width, req.height,
                              reactive_rgba);
  dump_detail::write_binary_file(output_dir / (stem + "reactive.bin"), view_reactive.data(),
                                 view_reactive.size() * sizeof(float));
  dump_detail::write_text_file(
      output_dir / (stem + "reactive.json"),
      dump_detail::build_plane_json(req, view_name, "reactive", "R32_SFLOAT", "VK_FORMAT_R8_UNORM",
                                    "owner_role_filtered", nullptr, stats));
  dump_detail::write_rgba_png(output_dir / (stem + "fsr_motion.png"), req.width, req.height,
                              fsr_motion_rgba);
  dump_detail::write_binary_file(output_dir / (stem + "fsr_motion.bin"), view_fsr_motion.data(),
                                 view_fsr_motion.size() * sizeof(std::array<float, 2>));
  dump_detail::write_text_file(
      output_dir / (stem + "fsr_motion.json"),
      dump_detail::build_plane_json(
          req, view_name, "fsr_motion", "RG32_SFLOAT", "VK_FORMAT_R32G32_SFLOAT",
          "owner_role_filtered",
          "prev_minus_curr_unjittered_internal_pixels_with_labelled_camera_fallback", stats));

  const auto &snap = *req.pair->current;
  if (req.frame_diagnostics) {
    const auto &d = *req.frame_diagnostics;
    const auto &p = d.view_path_draws[req.view_role];
    const auto &r = d.view_reason_draws[req.view_role];
    ::sdlfe::log::line(
        ::sdlfe::log::Level::info,
        "Temporal dump frame=%llu view=%s size=%ux%u history=%s valid=%u (%.2f%%) "
        "valid_static=%u valid_obj=%u inv_no_owner=%u(z0=%u,zpos=%u) inv_other=%u "
        "inv_unk=%u inv_hist=%u inv_comp=%u motion_mean=%.3f motion_max=%.3f jitter=%.4f,%.4f "
        "flushes=%llu draws=%llu paths(tl=%llu,ngpu=%llu,prigid=%llu,pskin=%llu,cpit=%llu) "
        "reasons(elig=%llu,stat=%llu,nolife=%llu,blend=%llu,morph=%llu,ovl=%llu,cyc=%llu,"
        "hgt=%llu,wview=%llu,ambig=%llu,noprev=%llu,fmism=%llu)\n",
        (unsigned long long)req.frame, view_name, req.width, req.height,
        history_valid ? "valid" : "invalid", stats.valid_pixels, stats.valid_percent,
        stats.valid_static_pixels, stats.valid_object_pixels, stats.invalid_no_owner_pixels,
        stats.invalid_no_owner_zero_depth_pixels, stats.invalid_no_owner_with_depth_pixels,
        stats.invalid_other_view_pixels, stats.invalid_unknown_owner_pixels,
        stats.invalid_history_pixels, stats.invalid_computation_pixels, stats.motion_mean,
        stats.motion_max, double(snap.jitter[0]), double(snap.jitter[1]),
        (unsigned long long)d.scene_flushes, (unsigned long long)d.total_draws,
        (unsigned long long)p[std::size_t(TemporalDrawPath::cpu_tl)],
        (unsigned long long)p[std::size_t(TemporalDrawPath::native_gpu)],
        (unsigned long long)p[std::size_t(TemporalDrawPath::prepared_gpu_rigid)],
        (unsigned long long)p[std::size_t(TemporalDrawPath::prepared_gpu_skinned)],
        (unsigned long long)p[std::size_t(TemporalDrawPath::cockpit_original)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::eligible_key)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::static_scenery)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::no_lifetime)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::blended)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::morphing)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::overlay)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::cycling)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::height)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::wrong_view)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::ambiguous)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::no_previous_pose)],
        (unsigned long long)r[std::size_t(TemporalKeyReason::history_frame_mismatch)]);
  } else {
    ::sdlfe::log::line(
        ::sdlfe::log::Level::info,
        "Temporal dump frame=%llu view=%s size=%ux%u history=%s valid=%u (%.2f%%) "
        "valid_static=%u valid_obj=%u inv_no_owner=%u(z0=%u,zpos=%u) inv_other=%u "
        "inv_unk=%u inv_hist=%u inv_comp=%u motion_mean=%.3f motion_max=%.3f jitter=%.4f,%.4f\n",
        (unsigned long long)req.frame, view_name, req.width, req.height,
        history_valid ? "valid" : "invalid", stats.valid_pixels, stats.valid_percent,
        stats.valid_static_pixels, stats.valid_object_pixels, stats.invalid_no_owner_pixels,
        stats.invalid_no_owner_zero_depth_pixels, stats.invalid_no_owner_with_depth_pixels,
        stats.invalid_other_view_pixels, stats.invalid_unknown_owner_pixels,
        stats.invalid_history_pixels, stats.invalid_computation_pixels, stats.motion_mean,
        stats.motion_max, double(snap.jitter[0]), double(snap.jitter[1]));
  }

  return stats;
}

} // namespace mw34::temporal
