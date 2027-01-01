#pragma once
// Which parts of the screen hold effect light the wet ground could mirror
// (#1338). The CPU marks them from the light sprites' own triangles, which is
// far cheaper than searching the finished picture for light on the GPU.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace mw34::world_rain {

class WetLightTiles {
public:
  static constexpr int kGrid = 256; // tiles per row and per column; matches shaders/wet_frame.glsl
  static constexpr int kWordsPerRow = kGrid / 32;
  using Words = std::array<std::uint32_t, std::size_t(kGrid) * kWordsPerRow>;

  // The same rule as wetTileSize in shaders/wet_frame.glsl.
  static int tile_size(int width, int height) {
    return std::max(64, (std::max(width, height) + kGrid - 1) / kGrid);
  }

  WetLightTiles(int width, int height)
      : size_(float(tile_size(width, height))), columns_(int(std::ceil(float(width) / size_))),
        rows_(int(std::ceil(float(height) / size_))) {}

  // Marks every tile a triangle touches and the tiles beside them, so an
  // unmarked tile is at least a whole tile away from any light.
  void mark_triangle(const std::array<std::array<float, 2>, 3> &corners) {
    float top = corners[0][1], bottom = corners[0][1];
    for (const auto &corner : corners) {
      if (!std::isfinite(corner[0]) || !std::isfinite(corner[1])) {
        words_.fill(~0u); // unknown extent: skip nothing
        return;
      }
      top = std::min(top, corner[1]);
      bottom = std::max(bottom, corner[1]);
    }
    const int first_row = tile_at(top, rows_), last_row = tile_at(bottom, rows_);
    for (int row = first_row; row <= last_row; ++row) {
      // Off-screen parts of the triangle count toward the nearest row.
      const float band_top = row == first_row ? top : float(row) * size_;
      const float band_bottom = row == last_row ? bottom : float(row + 1) * size_;
      mark_row(corners, row, band_top, band_bottom);
    }
  }

  bool marked(int column, int row) const {
    return (words_[std::size_t(row) * kWordsPerRow + column / 32] >> (column % 32) & 1u) != 0;
  }
  const Words &words() const { return words_; }

private:
  // Marks the columns the triangle spans between two heights. Worked out in
  // double, where the difference of two huge floats cannot overflow.
  void mark_row(const std::array<std::array<float, 2>, 3> &corners, int row, double band_top,
                double band_bottom) {
    double left = INFINITY, right = -INFINITY;
    const auto include = [&](double x) {
      left = std::min(left, x);
      right = std::max(right, x);
    };
    for (int i = 0; i < 3; ++i) {
      const std::array<double, 2> from{corners[i][0], corners[i][1]};
      const std::array<double, 2> to{corners[(i + 1) % 3][0], corners[(i + 1) % 3][1]};
      if (from[1] >= band_top && from[1] <= band_bottom)
        include(from[0]);
      for (const double y : {band_top, band_bottom}) {
        const bool crosses = (from[1] < y) != (to[1] < y);
        if (crosses)
          include(from[0] + (to[0] - from[0]) * ((y - from[1]) / (to[1] - from[1])));
      }
    }
    if (left > right)
      return;
    const int first = std::max(tile_at(left, columns_) - 1, 0);
    const int last = std::min(tile_at(right, columns_) + 1, columns_ - 1);
    for (int y = std::max(row - 1, 0); y <= std::min(row + 1, rows_ - 1); ++y)
      for (int x = first; x <= last; ++x)
        words_[std::size_t(y) * kWordsPerRow + x / 32] |= 1u << (x % 32);
  }
  int tile_at(double pixel, int count) const {
    return int(std::clamp(std::floor(pixel / size_), 0.0, double(count - 1)));
  }

  float size_;
  int columns_, rows_;
  Words words_{};
};

} // namespace mw34::world_rain
