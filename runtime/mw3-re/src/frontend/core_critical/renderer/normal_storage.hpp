#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace mw34::normal_storage {
inline constexpr std::uint32_t kClassifierVersion = 1;

inline bool qualifies_for_two_channels(const std::uint32_t *rgba, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        const std::uint32_t pixel = rgba[index];
        if ((pixel >> 24) != 255)
            return false;

        const int red = pixel & 0xff;
        const int green = (pixel >> 8) & 0xff;
        const int blue = (pixel >> 16) & 0xff;

        // Scaling the shader's clamped slopes by 127 keeps the input to sqrt exact.
        const int dx = std::max(red - 128, -127);
        const int dy = std::max(green - 128, -127);
        const int radicand = std::max(0, 127 * 127 - dx * dx - dy * dy);
        const int expected_blue =
            static_cast<int>(std::lround(128.0 + std::sqrt(static_cast<double>(radicand))));

        if (std::abs(blue - expected_blue) > 2)
            return false;
    }
    return true;
}

inline void pack_two_channels(unsigned char *destination, const std::uint32_t *rgba,
                              std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        const std::uint32_t pixel = rgba[index];
        const int red = pixel & 0xff;
        const int green = (pixel >> 8) & 0xff;

        destination[index * 2] = static_cast<unsigned char>(red);
        destination[index * 2 + 1] = static_cast<unsigned char>(green);
    }
}
} // namespace mw34::normal_storage
