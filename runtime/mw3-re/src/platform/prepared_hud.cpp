#include "platform/prepared_hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace platform {
namespace {
uint32_t word(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void fold(uint64_t& hash, uint32_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    hash ^= uint8_t(value >> (8 * i));
    hash *= 0x100000001b3ULL;
  }
}
float real(const uint8_t* bytes) {
  const uint32_t bits = word(bytes);
  float result;
  static_assert(sizeof result == sizeof bits);
  std::memcpy(&result, &bits, sizeof result);
  return result;
}
struct HudHeader {
  uint32_t width, height;
  float u0, v0, u1, v1;
  uint64_t bytes;  // decoded pixel bytes: width * height * 4
};
// The ONE MW3H-v1 header validator, shared by load_hud_image and
// load_hud_artwork so no second decoder exists. `remaining_bytes` is the
// caller's decode budget for the pixels (per input, or the combined
// ceiling); every fault throws exactly as load_hud_image always has.
HudHeader validate_hud_header(const uint8_t header[28], uint64_t file_size,
                              uint64_t remaining_bytes) {
  if (std::string(reinterpret_cast<const char*>(header), 4) != "MW3H")
    throw std::runtime_error("HUD artwork requires MW3H-v1");
  HudHeader parsed;
  parsed.width = word(header + 4);
  parsed.height = word(header + 8);
  parsed.u0 = real(header + 12);
  parsed.v0 = real(header + 16);
  parsed.u1 = real(header + 20);
  parsed.v1 = real(header + 24);
  parsed.bytes = uint64_t(parsed.width) * parsed.height * 4;
  // Exact bytes: no trailing data, and the decoded size within the caller's
  // remaining budget (the combined ceiling for standalone, named and legacy).
  if (!parsed.width || !parsed.height || parsed.width > 8192 || parsed.height > 8192 ||
      parsed.bytes > remaining_bytes || file_size != parsed.bytes + 28 ||
      !std::isfinite(parsed.u0) || !std::isfinite(parsed.v0) || !std::isfinite(parsed.u1) ||
      !std::isfinite(parsed.v1) || parsed.u0 < 0 || parsed.v0 < 0 || parsed.u0 >= parsed.u1 ||
      parsed.v0 >= parsed.v1 || parsed.u1 > 1 || parsed.v1 > 1)
    throw std::runtime_error("Invalid HUD artwork dimensions, bytes or UVs");
  return parsed;
}
}  // namespace
uint64_t hud_identity(unsigned width, unsigned height, const uint16_t* pixels, size_t count) {
  if (count != uint64_t(width) * height || (!pixels && count))
    throw std::runtime_error("HUD identity size mismatch");
  uint64_t hash = 0xcbf29ce484222325ULL;
  fold(hash, width, 4);
  fold(hash, height, 4);
  for (size_t i = 0; i < count; ++i) fold(hash, pixels[i], 2);
  return hash;
}
std::shared_ptr<HudImage> load_hud_image(const std::filesystem::path& file,
                                          uint64_t remaining_bytes) {
  std::ifstream input(file, std::ios::binary);
  uint8_t header[28]{};
  if (!input.read(reinterpret_cast<char*>(header), sizeof header))
    throw std::runtime_error("HUD artwork requires MW3H-v1");
  const HudHeader parsed =
      validate_hud_header(header, std::filesystem::file_size(file), remaining_bytes);
  auto image = std::make_shared<HudImage>();
  image->width = parsed.width;
  image->height = parsed.height;
  image->u0 = parsed.u0;
  image->v0 = parsed.v0;
  image->u1 = parsed.u1;
  image->v1 = parsed.v1;
  image->pixels.resize(size_t(parsed.bytes / 4));
  for (auto& pixel : image->pixels) {
    uint8_t rgba[4];
    if (!input.read(reinterpret_cast<char*>(rgba), 4))
      throw std::runtime_error("Truncated HUD artwork");
    const unsigned alpha = rgba[3];
    // Premultiply RGB by alpha once, here before any GPU filtering.
    pixel = (unsigned(rgba[0]) * alpha + 127) / 255 |
            ((unsigned(rgba[1]) * alpha + 127) / 255) << 8 |
            ((unsigned(rgba[2]) * alpha + 127) / 255) << 16 | alpha << 24;
  }
  return image;
}
HudArtwork load_hud_artwork(const std::filesystem::path& requested, uint64_t* combined_bytes,
                            uint64_t combined_limit) {
  auto directory = requested;
  if (std::filesystem::is_directory(directory / "ui" / "sprites")) directory /= "ui/sprites";
  if (!std::filesystem::is_directory(directory))
    throw std::runtime_error("HUD artwork directory is missing");
  // Gather the .rgba inputs first, in identity-ascending order, keeping the
  // legacy per-input validation: a bad name, a non-regular file or more than
  // 256 files is a per-input fault and throws, as before.
  struct Input {
    uint64_t identity;
    std::filesystem::path file;
  };
  std::vector<Input> inputs;
  for (const auto& file : std::filesystem::directory_iterator(directory)) {
    if (file.path().extension() != ".rgba") continue;
    const std::string name = file.path().stem().string();
    if (name.size() != 16 || name.find_first_not_of("0123456789abcdef") != std::string::npos ||
        !file.is_regular_file() || inputs.size() >= 256)
      throw std::runtime_error("Invalid or excessive HUD artwork identity");
    inputs.push_back({std::stoull(name, nullptr, 16), file.path()});
  }
  std::sort(inputs.begin(), inputs.end(),
            [](const Input& a, const Input& b) { return a.identity < b.identity; });
  // A truly empty input is the existing error, for both caller kinds.
  if (inputs.empty()) throw std::runtime_error("HUD artwork directory contains no MW3H sprites");
  HudArtwork images;
  if (!combined_bytes) {
    // Legacy callers (the menu loaders): unchanged. Each file decodes through
    // the shared MW3H-v1 decoder, charged against the directory's existing
    // 256-image / 512 MiB legacy budget; any fault throws.
    uint64_t total = 0;
    for (const auto& input : inputs) {
      auto image = load_hud_image(input.file, kHudDecodeLimitBytes - total);
      total += uint64_t(image->width) * image->height * 4;
      if (!images.emplace(input.identity, std::move(image)).second)
        throw std::runtime_error("Duplicate HUD artwork identity");
    }
    return images;
  }
  // Combined-ceiling callers (the GPU HUD): prevalidate every record's header
  // in a read-only loop through the one shared validator (pixels are not
  // decoded, so a rejected record never allocates its large buffer), then
  // decode only the fitting records. An overbudget record is skipped with a
  // diagnostic and the walk continues to smaller later files; aggregate
  // overflow never throws here.
  const uint64_t limit = std::min(combined_limit, kHudDecodeLimitBytes);
  uint64_t total = *combined_bytes;
  uint64_t reserved = total;
  uint64_t input_bytes = 0;
  std::vector<const Input*> accepted;
  for (const auto& input : inputs) {
    std::ifstream file(input.file, std::ios::binary);
    uint8_t header[28]{};
    if (!file.read(reinterpret_cast<char*>(header), sizeof header))
      throw std::runtime_error("HUD artwork requires MW3H-v1");
    // Validate the whole input even when the combined budget excludes its
    // pixels, preserving the legacy directory ceiling and bad-file failures.
    const HudHeader parsed =
        validate_hud_header(header, std::filesystem::file_size(input.file), kHudDecodeLimitBytes);
    if (parsed.bytes > kHudDecodeLimitBytes - input_bytes)
      throw std::runtime_error("HUD artwork directory exceeds its decoded byte limit");
    input_bytes += parsed.bytes;
    if (reserved > limit || parsed.bytes > limit - reserved) {
      std::fprintf(stderr,
                   "HUD artwork %s (%llu bytes) exceeds the combined decoded byte limit; skipped\n",
                   input.file.filename().string().c_str(),
                   static_cast<unsigned long long>(parsed.bytes));
      continue;
    }
    accepted.push_back(&input);
    reserved += parsed.bytes;
  }
  for (const Input* input : accepted) {
    // The shared decoder decodes the accepted pixels once, against what is
    // left of the combined ceiling.
    auto image = load_hud_image(input->file, limit - total);
    total += uint64_t(image->width) * image->height * 4;
    if (!images.emplace(input->identity, std::move(image)).second)
      throw std::runtime_error("Duplicate HUD artwork identity");
  }
  *combined_bytes = total;
  return images;
}
}  // namespace platform
