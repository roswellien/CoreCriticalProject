#pragma once

#include <SDL3/SDL.h>

#include "camera_history.hpp"
#include "frontend/sdl/log.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace mw34::temporal {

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
};

struct TemporalDumpStats {
  unsigned valid_pixels{};
  double valid_percent{};
  double motion_mean{};
  double motion_max{};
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

inline std::string build_plane_json(const TemporalDumpViewRequest &req, const char *view_name,
                                    const char *plane_name, const char *format,
                                    const char *source_format, const char *view_isolation,
                                    const char *motion_convention, const TemporalDumpStats &stats) {
  const auto &snap = *req.pair->current;
  const std::size_t total_pixels = std::size_t(req.width) * req.height;
  std::string json;
  json.reserve(512);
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
  json += "  \"motion_max_px\": " + json_number(stats.motion_max) + "\n";
  json += "}\n";
  return json;
}

} // namespace dump_detail

inline TemporalDumpStats write_temporal_view_dump(const std::string &directory_override,
                                                  const TemporalDumpViewRequest &req) {
  static_assert(std::endian::native == std::endian::little,
                "Temporal dump raw float output requires little-endian host");
  if (!req.pair || !req.pair->current || !req.depth || !req.motion || !req.validity ||
      !req.owner_mask)
    throw std::runtime_error("Temporal dump request is missing required buffers or snapshot");
  if (req.view_role > 1u)
    throw std::runtime_error("Temporal dump unsupported view role");
  if (!req.width || !req.height)
    throw std::runtime_error("Temporal dump has zero image extent");

  const std::size_t pixel_count = std::size_t(req.width) * req.height;
  if (req.depth->size() != pixel_count || req.motion->size() != pixel_count ||
      req.validity->size() != pixel_count || req.owner_mask->size() != pixel_count)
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

  constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
  std::uint64_t valid_count = 0;
  double motion_sum = 0.0;
  double motion_max = 0.0;

  for (std::size_t i = 0; i < pixel_count; ++i) {
    const std::size_t rgba_idx = i * 4u;
    const std::uint8_t owner = (*req.owner_mask)[i];
    const bool owner_matches =
        req.view_role == 0u ? (owner == 128u || owner == 64u) : (owner == 255u || owner == 192u);
    const bool pixel_valid = history_valid && ((*req.validity)[i] != 0u) && owner_matches;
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

    const float depth_val = (*req.depth)[i];
    const float clamped_depth = std::isfinite(depth_val) ? std::clamp(depth_val, 0.0f, 1.0f) : 0.0f;
    const auto depth_byte = static_cast<std::uint8_t>(std::lround(clamped_depth * 255.0f));
    depth_rgba[rgba_idx + 0u] = depth_byte;
    depth_rgba[rgba_idx + 1u] = depth_byte;
    depth_rgba[rgba_idx + 2u] = depth_byte;
    depth_rgba[rgba_idx + 3u] = 255u;
  }

  TemporalDumpStats stats{};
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

  const auto &snap = *req.pair->current;
  ::sdlfe::log::line(
      ::sdlfe::log::Level::info,
      "Temporal dump frame=%llu view=%s size=%ux%u history=%s valid=%u (%.2f%%) "
      "motion_mean=%.3f motion_max=%.3f jitter=%.4f,%.4f\n",
      (unsigned long long)req.frame, view_name, req.width, req.height,
      history_valid ? "valid" : "invalid", stats.valid_pixels, stats.valid_percent,
      stats.motion_mean, stats.motion_max, double(snap.jitter[0]), double(snap.jitter[1]));

  return stats;
}

} // namespace mw34::temporal
