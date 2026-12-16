#pragma once

#include "effect_light_ranking.hpp"
#include "headlight_catalog.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace mw34::headlights {

// Conservative world-unit bounds for the stock profile's authored mounts.
inline constexpr std::size_t max_lens_count = 8;
inline constexpr float lens_radius = 0.35f;
inline constexpr float lens_depth_tolerance = 0.22f;

inline std::optional<effects::Candidate> spotlight(const Lamp &lamp,
                                                   const std::array<double, 16> &world,
                                                   double envelope, std::uint64_t source) {
    if (!(envelope > 0 && envelope <= 1) || !source ||
        (lamp.space != "guest_node" && lamp.space != "donor_bone" &&
         lamp.space != "mesh_batch"))
        return std::nullopt;

    std::array<double, 3> position{}, direction{};
    for (unsigned row = 0; row < 3; ++row) {
        position[row] = world[row * 4 + 3];
        for (unsigned col = 0; col < 3; ++col) {
            position[row] += world[row * 4 + col] * lamp.position[col];
            direction[row] += world[row * 4 + col] * lamp.direction[col];
        }
        if (!(std::abs(position[row]) <= std::numeric_limits<float>::max()))
            return std::nullopt;
    }
    const auto length = std::hypot(direction[0], direction[1], direction[2]);
    if (!(length > 0) || !std::isfinite(length))
        return std::nullopt;

    effects::Candidate candidate{};
    for (unsigned axis = 0; axis < 3; ++axis) {
        candidate.light.start[axis] = float(position[axis]);
        candidate.light.end[axis] = float(direction[axis] / length);
        candidate.light.color[axis] = lamp.color[axis];
    }
    candidate.light.start[3] = lamp.range;
    candidate.light.end[3] = 2;
    candidate.light.color[3] = float(lamp.intensity * envelope);
    constexpr double radians_per_degree = 0.017453292519943295;
    candidate.cone = {float(std::cos(lamp.inner_angle * radians_per_degree)),
                      float(std::cos(lamp.outer_angle * radians_per_degree)), 1, 0};
    candidate.source = source;
    candidate.headlight = true;  // admitted before every other light (#913)
    return candidate;
}

struct LensEmitter {
    std::array<float, 3> position{};
    std::array<float, 3> direction{};
    std::array<float, 3> color{};
    float radius{lens_radius};
    float depth_tolerance{lens_depth_tolerance};
    float fade{};
};

// Owned numeric payload matching DrawEmissions (params.z = lens count, 3 Float4 rows per lens).
struct LensPayload {
    std::array<float, 4> params{};
    std::array<std::array<float, 4>, max_lens_count * 3> rows{};
    std::size_t count{};

    std::size_t row_count() const noexcept { return count * 3; }
    bool empty() const noexcept { return count == 0; }
};

inline std::optional<LensEmitter> lens_emitter(const Lamp &lamp,
                                               const std::array<double, 16> &world,
                                               double envelope, std::uint64_t source,
                                               float radius = lens_radius,
                                               float depth_tolerance = lens_depth_tolerance,
                                               bool replacement = false) {
    if ((!replacement && lamp.space != "guest_node") || !std::isfinite(radius) || !(radius > 0.f) ||
        !std::isfinite(depth_tolerance) || !(depth_tolerance > 0.f))
        return std::nullopt;
    for (float c : lamp.color)
        if (!std::isfinite(c) || c < 0.f || c > 1.f)
            return std::nullopt;
    const auto candidate = spotlight(lamp, world, envelope, source);
    if (!candidate)
        return std::nullopt;
    LensEmitter emitter{};
    for (unsigned axis = 0; axis < 3; ++axis) {
        emitter.position[axis] = candidate->light.start[axis];
        emitter.direction[axis] = candidate->light.end[axis];
        emitter.color[axis] = lamp.color[axis];
        if (!std::isfinite(emitter.position[axis]) || !std::isfinite(emitter.direction[axis]))
            return std::nullopt;
    }
    const double dir_length =
        std::hypot(double(emitter.direction[0]), double(emitter.direction[1]),
                   double(emitter.direction[2]));
    if (!std::isfinite(dir_length) || !(dir_length > 0.5))
        return std::nullopt;
    emitter.radius = radius;
    emitter.depth_tolerance = depth_tolerance;
    emitter.fade = float(envelope);
    if (!std::isfinite(emitter.fade) || !(emitter.fade > 0.f) || emitter.fade > 1.f)
        return std::nullopt;
    return emitter;
}

inline std::optional<LensPayload> pack_lens_payload(const std::vector<LensEmitter> &lenses,
                                                      bool surface_point = false) {
    if (lenses.size() > max_lens_count)
        return std::nullopt;
    LensPayload payload{};
    if (lenses.empty())
        return payload;
    for (std::size_t index = 0; index < lenses.size(); ++index) {
        const auto &lens = lenses[index];
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(lens.position[axis]) || !std::isfinite(lens.direction[axis]) ||
                !std::isfinite(lens.color[axis]) || lens.color[axis] < 0.f || lens.color[axis] > 1.f)
                return std::nullopt;
        }
        if (!std::isfinite(lens.radius) || !(lens.radius > 0.f) ||
            !std::isfinite(lens.depth_tolerance) || !(lens.depth_tolerance > 0.f) ||
            !std::isfinite(lens.fade) || !(lens.fade > 0.f) || lens.fade > 1.f)
            return std::nullopt;
        const double length = std::hypot(double(lens.direction[0]), double(lens.direction[1]),
                                         double(lens.direction[2]));
        if (!std::isfinite(length) || !(length > 0.0))
            return std::nullopt;
        const std::size_t base = index * 3;
        payload.rows[base + 0] = {lens.position[0], lens.position[1], lens.position[2], lens.radius};
        payload.rows[base + 1] = {float(lens.direction[0] / length),
                                  float(lens.direction[1] / length),
                                  float(lens.direction[2] / length), lens.depth_tolerance};
        payload.rows[base + 2] = {lens.color[0], lens.color[1], lens.color[2], lens.fade};
    }
    payload.count = lenses.size();
    payload.params = {0.f, 0.f, float(payload.count), surface_point ? 1.f : 0.f};
    return payload;
}

struct LiveLensMount {
    Lamp lamp;
    std::uintptr_t mount_node{};
    std::uint64_t stable_id{};
    std::optional<LensEmitter> prepared_lens;
};

// Match a draw node's live singly-parented same-asset ancestry (draw node first,
// asset root last) against recorded opaque mount IDs without dereferencing them.
inline std::vector<std::size_t> match_live_lens_mounts(
    const std::vector<std::uintptr_t> &live_ancestry, std::uintptr_t owner_root,
    const std::vector<LiveLensMount> &entries, const std::set<std::string> &retired_emitters) {
    std::vector<std::size_t> matched;
    if (!owner_root || live_ancestry.empty() || live_ancestry.back() != owner_root)
        return matched;
    for (std::size_t index = 0; index < entries.size() && matched.size() < max_lens_count;
         ++index) {
        const auto &entry = entries[index];
        if (!entry.mount_node || retired_emitters.count(entry.lamp.id))
            continue;
        if (std::find(live_ancestry.begin(), live_ancestry.end(), entry.mount_node) !=
            live_ancestry.end())
            matched.push_back(index);
    }
    return matched;
}

} // namespace mw34::headlights
