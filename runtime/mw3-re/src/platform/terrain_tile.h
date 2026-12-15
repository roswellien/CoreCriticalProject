#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace platform {

inline std::int32_t terrain_tile_index(double centre, double tile_size) {
    const double tile = std::floor(centre / tile_size);
    if (!std::isfinite(tile) || tile < static_cast<double>(std::numeric_limits<std::int32_t>::min()) || tile > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
        throw std::runtime_error("Terrain detail: tile index out of range");
    }
    return static_cast<std::int32_t>(tile);
}

} // namespace platform
