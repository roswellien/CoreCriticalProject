#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>

namespace mw34::normal_storage {

// Two-channel normal maps (#1008). A unit normal's third part follows from its
// first two, so such a map can go to the card as red and green alone, at half
// the memory, and sun_scene.frag works out blue again while sampling.

// How far a stored blue may sit from the recomputed one, in 1/255 steps: the
// rounding of maps written from unit normals. Anything further off was authored
// that way and must keep its own blue.
constexpr int kBlueTolerance = 2;

// The blue the shader recomputes, for every red (low byte) and green (high
// byte) pair. A table, because a mission checks over a billion texels while loading.
inline const std::array<std::uint8_t, 65536> &recomputed_blue() {
  using Table = std::array<std::uint8_t, 65536>;
  static const std::unique_ptr<const Table> table = [] {
    auto values = std::make_unique<Table>();
    for (int green = 0; green < 256; ++green) {
      for (int red = 0; red < 256; ++red) {
        // The shader's decode, (byte - 128) / 127 held at -1, scaled by 127 so
        // the value under the root stays a whole number.
        const int x = std::max(red - 128, -127);
        const int y = std::max(green - 128, -127);
        const int z_squared = std::max(0, 127 * 127 - x * x - y * y);
        const long blue = std::lround(128.0 + std::sqrt(double(z_squared)));
        (*values)[std::size_t(green * 256 + red)] = std::uint8_t(blue);
      }
    }
    return std::unique_ptr<const Table>(std::move(values));
  }();
  return *table;
}

// Whether every texel can lose its blue and alpha: alpha is 255 (cloud relief
// and surf masks keep data there) and blue is what the shader would recompute.
inline bool qualifies_for_two_channels(const std::uint32_t *rgba, std::size_t count) {
  const auto &expected_blue = recomputed_blue();
  for (std::size_t index = 0; index < count; ++index) {
    const std::uint32_t texel = rgba[index];
    const bool opaque = texel >> 24 == 255;
    const int blue = int((texel >> 16) & 0xff);
    if (!opaque || std::abs(blue - int(expected_blue[texel & 0xffff])) > kBlueTolerance)
      return false;
  }
  return true;
}

} // namespace mw34::normal_storage
