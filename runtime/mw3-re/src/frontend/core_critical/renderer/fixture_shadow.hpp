#pragma once
#include <algorithm>
#include <array>
#include <cmath>

#include "effect_lighting.hpp"

namespace mw34::fixture_shadow {
using Point = std::array<float, 3>;
using Matrix = std::array<float, 12>;
using Clip = std::array<float, 16>;
inline constexpr unsigned columns = 16, rows = 24;
// Each shadowed light takes six atlas tiles, one per cube face, so the atlas
// holds kShadowSlots lights. A light's slot, not its place in the light list,
// picks its tiles (#913): the list holds up to effects::capacity lights.
inline constexpr unsigned kFacesPerLight = 6;
inline constexpr unsigned kShadowSlots = columns * rows / kFacesPerLight;
static_assert(columns * rows % kFacesPerLight == 0, "The atlas must hold whole lights");

// Gives the first kShadowSlots lights after the weapon prefix (headlights,
// then map lamps) a shadow slot: shadow[i].x = slot + 1, then the depth
// range's near plane, far plane (the light's reach) and receiver bias.
// Weapon lights and lights past the slots get none (x = 0).
inline void assign_shadow_slots(effects::Uniform &lights) {
    const unsigned count = std::min(unsigned(lights.params[0]), effects::capacity);
    const unsigned weapons = std::min(unsigned(lights.params[1]), count);
    for (auto &meta : lights.shadow)
        meta = {};
    for (unsigned i = weapons; i < count && i - weapons < kShadowSlots; ++i)
        lights.shadow[i] = {float(i - weapons + 1), .10f, lights.lights[i].start[3], .025f};
}

// The atlas tile of a light's cube face; slot_plus_one is shadow[i].x.
inline unsigned atlas_tile(float slot_plus_one, unsigned face) {
    return (unsigned(slot_plus_one + .5f) - 1) * kFacesPerLight + face;
}
inline constexpr Matrix identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

// Positive-forward cube faces. The receiver uses these same axis conventions.
inline Clip face(const Point &eye, unsigned side, float near_plane, float far_plane) {
    static constexpr std::array<std::array<Point, 3>, 6> axes{
        {{{{0, 0, -1}, {0, -1, 0}, {1, 0, 0}}},
         {{{0, 0, 1}, {0, -1, 0}, {-1, 0, 0}}},
         {{{1, 0, 0}, {0, 0, 1}, {0, 1, 0}}},
         {{{1, 0, 0}, {0, 0, -1}, {0, -1, 0}}},
         {{{1, 0, 0}, {0, -1, 0}, {0, 0, 1}}},
         {{{-1, 0, 0}, {0, -1, 0}, {0, 0, -1}}}}};
    Clip result{};
    for (unsigned r = 0; r < 3; ++r) {
        for (unsigned c = 0; c < 3; ++c)
            result[r * 4 + c] = axes[side][r][c];
        for (unsigned c = 0; c < 3; ++c)
            result[r * 4 + 3] -= axes[side][r][c] * eye[c];
    }
    for (unsigned c = 0; c < 4; ++c)
        result[12 + c] = result[8 + c];
    const float a = far_plane / (far_plane - near_plane);
    const float b = far_plane * near_plane / (far_plane - near_plane);
    for (unsigned c = 0; c < 4; ++c)
        result[8 + c] *= a;
    result[11] -= b;
    return result;
}

inline Clip compose(const Clip &clip, const Matrix &world) {
    Clip result{};
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 3; ++c)
            for (unsigned k = 0; k < 3; ++k)
                result[r * 4 + c] += clip[r * 4 + k] * world[k * 4 + c];
        result[r * 4 + 3] = clip[r * 4 + 3];
        for (unsigned k = 0; k < 3; ++k)
            result[r * 4 + 3] += clip[r * 4 + k] * world[k * 4 + 3];
    }
    return result;
}

struct Bounds {
    Point low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
    void add(const Point &p) {
        for (unsigned i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], p[i]);
            high[i] = std::max(high[i], p[i]);
        }
    }
    bool overlaps(const Point &p, float radius) const {
        float distance2 = 0;
        for (unsigned i = 0; i < 3; ++i) {
            const float d = p[i] - std::clamp(p[i], low[i], high[i]);
            distance2 += d * d;
        }
        return distance2 < radius * radius;
    }
};
} // namespace mw34::fixture_shadow
