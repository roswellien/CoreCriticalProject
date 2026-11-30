#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

namespace platform {
// Owned premultiplied RGBA, ready for GPU filtering. UVs select the logical
// image inside an artwork or text resource; native positions/crops stay intact.
struct HudImage {
  unsigned width{}, height{};
  float u0{}, v0{}, u1{1}, v1{1};
  std::vector<uint32_t> pixels;
};
using HudArtwork = std::map<uint64_t, std::shared_ptr<const HudImage>>;
// The combined decoded-HUD-image ceiling (contract 4): standalone legacy
// roots, pack named records and pack legacy bindings together charge this.
constexpr uint64_t kHudDecodeLimitBytes = 512ULL * 1024 * 1024;
// Decodes one MW3H-v1 file: exact 28-byte header ("MW3H", little-endian width
// and height, float32 u0,v0,u1,v1), dimensions 1..8192, exact file size
// (28 + width*height*4, no trailing bytes), finite ordered UVs, and the decoded
// byte count within `remaining_bytes`. RGB is premultiplied by alpha once,
// before any GPU filtering. Throws std::runtime_error on any fault or when the
// image does not fit the remaining decode budget.
std::shared_ptr<HudImage> load_hud_image(const std::filesystem::path& file,
                                          uint64_t remaining_bytes);
// Loads every MW3H-v1 sprite of a standalone legacy directory (or its
// ui/sprites subfolder), in identity-ascending order, first identity wins.
// With `combined_bytes` null (the menu loaders) the behavior is the legacy
// one: each file decodes through load_hud_image against the directory's own
// 256-image / 512 MiB budget and any fault throws. With `combined_bytes`
// set (the GPU HUD) accepted records are charged into *combined_bytes
// against `combined_limit` (itself clamped to kHudDecodeLimitBytes): a
// record that does not fit is skipped with a diagnostic and the walk
// continues to smaller later files, so aggregate overflow never throws;
// a directory whose records are all excluded yields an empty map, while a
// directory with no .rgba files at all still throws.
HudArtwork load_hud_artwork(const std::filesystem::path& directory,
                            uint64_t* combined_bytes = nullptr,
                            uint64_t combined_limit = kHudDecodeLimitBytes);
uint64_t hud_identity(unsigned width, unsigned height, const uint16_t* opaque_pixels, size_t count);
inline uint64_t hud_identity(unsigned width, unsigned height, const std::vector<uint16_t>& pixels) {
  return hud_identity(width, height, pixels.data(), pixels.size());
}
}  // namespace platform
