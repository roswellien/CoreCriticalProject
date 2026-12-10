#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace mw34::effects {
// Effect lights per frame (#913). 192 keeps the std140 uniform below at
// 15,376 bytes, inside the 16,384 bytes every Vulkan device must allow for a
// uniform buffer, so every GPU gets the same limit. The tile culling shader
// (light_cull_tiled.comp) and sun_scene.frag size their arrays from it.
inline constexpr unsigned capacity = 192;
// Slots only weapon lights may use (#913): headlights and map lamps together
// take at most capacity - kWeaponReserve.
inline constexpr unsigned kWeaponReserve = 48;
struct alignas(16) Light {
    std::array<float, 4> start{}, end{}, color{};
};
struct alignas(16) Uniform {
    std::array<float, 4> params{};
    std::array<Light, capacity> lights{};
    std::array<std::array<float, 4>, capacity> shadow{};
    // Appended to preserve the original light/shadow prefix. z=0 retains legacy spots.
    std::array<std::array<float, 4>, capacity> cones{};
};
static_assert(sizeof(Light) == 48 && sizeof(Uniform) == 16 + 80 * capacity);
static_assert(sizeof(Uniform) <= 16384, "The effect light uniform must fit Vulkan's guaranteed uniform range");
using Point = std::array<float, 3>;

// Why a screen-space vertex could not be turned back into a world position.
enum class PlaceFailure { none, projection, outside_world };

// Rebuilds a world point from a transformed vertex (screen x and y, depth = near / z)
// using the frame's projection terms p and the camera-to-world matrix w. Returns the
// failure instead of throwing, so a caller can leave one bad draw out of the effect
// lighting without ending the game (#859). out is only written on success.
inline PlaceFailure try_reconstruct(float x, float y, float depth, const std::array<float, 6> &p,
                                    const std::array<float, 12> &w, Point &out) {
    if (!std::isfinite(depth) || depth <= 0 || !std::isfinite(x) || !std::isfinite(y) ||
        p[1] == 0 || p[2] == 0)
        return PlaceFailure::projection;
    const Point c{(x - p[3]) / (p[1] * depth), (y - p[4]) / (p[2] * depth), p[0] / depth};
    Point q{};
    for (unsigned i = 0; i < 3; ++i) {
        q[i] = w[i * 4 + 3];
        for (unsigned j = 0; j < 3; ++j)
            q[i] += w[i * 4 + j] * c[j];
        if (!std::isfinite(q[i]) || std::abs(q[i]) > 1000000)
            return PlaceFailure::outside_world;
    }
    out = q;
    return PlaceFailure::none;
}

inline const char *place_failure_name(PlaceFailure failure) {
    switch (failure) {
    case PlaceFailure::projection:
        return "invalid projection";
    case PlaceFailure::outside_world:
        return "outside supported world";
    case PlaceFailure::none:
        break;
    }
    return "none";
}

inline Point reconstruct(float x, float y, float depth, const std::array<float, 6> &p,
                         const std::array<float, 12> &w) {
    Point q{};
    const PlaceFailure failure = try_reconstruct(x, y, depth, p, w, q);
    if (failure == PlaceFailure::projection)
        throw std::runtime_error("Invalid effect source projection");
    if (failure == PlaceFailure::outside_world)
        throw std::runtime_error("Effect source position outside supported world");
    return q;
}

// The one warning line both callers log the first time a texture is skipped, so a
// player's log names the texture and the bad vertex values.
inline std::string skip_message(const char *site, const std::string &texture, int vertex,
                                int count, float x, float y, float depth, PlaceFailure why) {
    // Only the numbers go through a fixed buffer; the texture name is appended as a
    // string, so a long name can never cut off the failure kind or the newline.
    char values[160];
    std::snprintf(values, sizeof(values), "vertex %d of %d: sx %g sy %g sz %g", vertex, count,
                  static_cast<double>(x), static_cast<double>(y), static_cast<double>(depth));
    return std::string("Effect lights: warning: skipped a draw the effect lighting can't place "
                       "(site ") +
           site + ", texture " + texture + ", " + values + "; " + place_failure_name(why) +
           "); it is left out of the effect lighting (logged once per texture)\n";
}

// Counts skipped draws and remembers which keys (textures) were already logged. Holds no
// lock: each caller owns its own report on the one thread that uses it.
class SkipReport {
    std::unordered_set<std::string> logged_;
    std::uint64_t count_{};

  public:
    // Counts one skip; true only the first time key is seen, when the caller should log.
    bool first(const std::string &key) {
        ++count_;
        return logged_.insert(key).second;
    }
    std::uint64_t count() const { return count_; }
};
}
