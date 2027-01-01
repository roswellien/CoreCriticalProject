#pragma once

#include "native_alpha_profile.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

// Raw polygon arithmetic ABI. Words are IEEE source bits, never CPU-lit colours.
// Production consumes native position/state inputs and retains colour results on device.
namespace cc::geometry::alpha {
inline constexpr unsigned header_words = 128;
inline constexpr unsigned polygon_words = 16;
inline constexpr unsigned capacity = 128;
enum Header : unsigned {
    version,
    model_flags,
    vertices,
    normals,
    polygons,
    clip_mask,
    near_z,
    clip_near,
    far_z,
    fx,
    fy,
    cx,
    cy,
    left,
    top,
    right,
    bottom,
    backface,
    vertex_shading,
    fixed,
    precision53,
    identity,
    light_enabled,
    diffuse,
    ambient,
    direction, // direction occupies 3 words
    light_flags = 28,
    cache,
    refresh_cache,
    no_sun,
    matrix = 32,
    fog_y = 44,
    fog_enabled = 48,
    fog_near,
    fog_far,
    fog_inv,
    fog_near_sq,
    fog_far_sq,
    fog_low,
    fog_high,
    fog_inv_alt,
    edge_start,
    edge_inv,
    fog_colour = 59,
    centre = 62,
    radius = 65,
    position_offset,
    normal_offset,
    polygon_offset,
    camera_offset,
    rotated_offset,
    factor_offset,
    record_offset,
    status,
    needs,
    fog_any,
    vertex_normals,
    light_full,
    light_reach,
    light_work,
    arithmetic_cases,
    screen_input,
    stateful,
    cloud_enabled,
    cloud_camera,
    cloud_offset = 96,
    cloud_scale = 99,
    cloud_u,
    cloud_v,
    cloud_amplitude,
    cloud_base,
    last_polygon,
    light_vertex_normals,
    poly_vertex_normals,
    device_fog_colour,
    fog_computed = 110,
    cache_stamp,
    clip3d_used,
    native_inputs,
    cache_commit, // 1: stamp-only (all two-sided); 2: constant-one CPU payload.
    total_words,  // Device extent; zero retains the full diagnostic-vector ABI.
    input_words,
    point_offset, // 64 native point slots; record scratch itself is GPU-only.
};
enum PolygonWord : unsigned {
    flags,
    indices,
    normal_indices,
    colours,
    uv,
    baked,
    output,
    output_count,
    draw_flags,
    varying,
    visible,
    output_indices,
    skip_native,
    reserved_indices,
};

inline std::size_t packet_words(const std::vector<std::uint32_t> &words) {
    return words.size() >= header_words && words[version] == 5984 && words[total_words]
               ? words[total_words]
               : words.size();
}
inline std::size_t uploaded_words(const std::vector<std::uint32_t> &words) {
    return words.size() >= header_words && words[version] == 5984 && words[total_words]
               ? words[input_words]
               : words.size();
}
// Only diagnostics need a host image of writable scratch and unwritten tails.
inline void materialize_diagnostic_words(std::vector<std::uint32_t> &words) {
    if (words.size() >= header_words && words[version] == 5984 && words[total_words]) {
        words.resize(packet_words(words), 0);
        std::fill(words.begin() + words[input_words], words.end(), 0);
        for (unsigned i = 0; i < 64; ++i)
            words[words[record_offset] + 8 * i + 1] = words[words[point_offset] + i];
    }
}
inline bool diagnostic_uses_native_hypot(const std::vector<std::uint32_t> &words) {
    if (words.size() < 4)
        return false;
    if (words[version] == 5985)
        return true;
    if (words.size() < header_words || words[version] != 5984 || words[native_inputs])
        return false;
    float inverse_range;
    std::memcpy(&inverse_range, &words[edge_inv], sizeof(inverse_range));
    return (words[model_flags] & 2u) && inverse_range > 0;
}
inline void validate_words(const std::vector<std::uint32_t> &words) {
    profile::Scope timer(profile::validate);
    const auto total = packet_words(words);
    const auto span = [&](std::uint32_t offset, std::uint64_t count) {
        if (offset < header_words || offset > total || count > total - offset)
            throw std::invalid_argument("Native alpha range outside owned words");
    };
    if (words.size() < 4 || words.size() > 16 * 1024 * 1024)
        throw std::invalid_argument("Native alpha word count outside contract");
    if (words[version] == 5985 || words[version] == 5986) {
        if (!words[1] || words[1] > 65535 || words.size() != 4 + 8 * std::uint64_t(words[1]))
            throw std::invalid_argument("Native alpha arithmetic row count outside contract");
        return;
    }
    if (words[version] != 5984 || words.size() < header_words || !words[vertices] ||
        words[vertices] > 1216 || words[normals] > 1216 || !words[polygons] ||
        words[polygons] > 6000 || words[refresh_cache] > 1 ||
        (words[refresh_cache] && (!words[cache] || !words[stateful])))
        throw std::invalid_argument("Native alpha raw model outside diagnostic contract");
    const auto input_size = uploaded_words(words);
    if (total > 16 * 1024 * 1024 || input_size < header_words || input_size > total ||
        input_size > words.size() || (words.size() != input_size && words.size() != total))
        throw std::invalid_argument("Native alpha word count outside contract");
    const auto input_span = [&](unsigned offset, std::uint64_t count) {
        span(offset, count);
        if (offset > input_size || count > input_size - offset)
            throw std::invalid_argument("Native alpha range outside owned words");
    };
    const auto output_span = [&](unsigned offset, std::uint64_t count) {
        span(offset, count);
        if (words[total_words] && offset < input_size)
            throw std::invalid_argument("Native alpha writable/source alias");
    };
    if (words[cache_commit] > 2)
        throw std::invalid_argument("Native alpha constant cache commit outside contract");
    if (words[native_inputs] > 1 || (words[native_inputs] && !words[stateful]))
        throw std::invalid_argument("Native alpha prelude marker outside contract");
    if (words[screen_input] > 1 ||
        (words[screen_input] && ((words[model_flags] & 3) || words[light_enabled] ||
                                 words[clip_mask] != 15 || words[fixed])))
        throw std::invalid_argument(
            "Native alpha screen witness must be unlit, unfogged and screen-only");
    // Read/read aliases (for example vertex and normal indices) are legal.
    // A writable alias could corrupt a later count or pointer in the same dispatch.
    using Range = std::pair<std::uint64_t, std::uint64_t>;
    std::vector<Range> reads, writes;
    const auto range = [&](auto &ranges, unsigned offset, std::uint64_t count) {
        span(offset, count);
        if (count)
            ranges.emplace_back(offset, offset + count);
    };
    reads.reserve(3 + 5 * words[polygons]);
    writes.reserve(5 + 3 * words[polygons]);
    input_span(words[position_offset], 3 * std::uint64_t(words[vertices]));
    input_span(words[normal_offset], 3 * std::uint64_t(words[normals]));
    input_span(words[camera_offset], 3 * std::uint64_t(words[vertices]));
    input_span(words[rotated_offset], 3 * std::uint64_t(words[normals]));
    input_span(words[factor_offset], words[vertices]);
    output_span(words[record_offset], capacity * 8);
    input_span(words[polygon_offset], polygon_words * std::uint64_t(words[polygons]));
    if (words[total_words]) {
        input_span(words[point_offset], 64);
        range(reads, words[point_offset], 64);
    }
    range(reads, words[position_offset], 3 * std::uint64_t(words[vertices]));
    range(reads, words[normal_offset], 3 * std::uint64_t(words[normals]));
    range(writes, words[polygon_offset], polygon_words * std::uint64_t(words[polygons]));
    range(writes, words[camera_offset], 3 * std::uint64_t(words[vertices]));
    range(writes, words[rotated_offset], 3 * std::uint64_t(words[normals]));
    range(writes, words[factor_offset], words[vertices]);
    range(writes, words[record_offset], capacity * 8);
    for (unsigned i = 0; i < words[polygons]; ++i) {
        const auto p = words[polygon_offset] + polygon_words * i;
        const auto n = words[p + flags] & 255;
        if (words[native_inputs] &&
            (words[p + reserved_indices] > (capacity - 2) * 3 || words[p + reserved_indices] % 3))
            throw std::invalid_argument("Native alpha reserved index count outside contract");
        if (words[p + skip_native] > 1)
            throw std::invalid_argument("Native alpha omission flag outside contract");
        if (n < 3 || n > 64 || (words[p + flags] & 1024))
            throw std::invalid_argument("Native alpha diagnostic requires a polygon, not a strip");
        input_span(words[p + indices], n);
        input_span(words[p + normal_indices], n);
        input_span(words[p + colours], 3 * n);
        input_span(words[p + uv], 2 * n);
        input_span(words[p + baked], n);
        output_span(words[p + output], capacity * 8);
        if (words[stateful])
            output_span(words[p + output_indices], (capacity - 2) * 3);
        range(reads, words[p + indices], n);
        range(reads, words[p + normal_indices], n);
        range(reads, words[p + colours], 3 * n);
        range(reads, words[p + uv], 2 * n);
        if (words[refresh_cache])
            range(writes, words[p + baked], n);
        else
            range(reads, words[p + baked], n);
        range(writes, words[p + output], capacity * 8);
        if (words[stateful])
            range(writes, words[p + output_indices], (capacity - 2) * 3);
        const bool vertex_normal_reads = words[vertex_shading] && words[normals];
        const bool bake_normal_reads = words[refresh_cache] && !(words[p + flags] & 256u) &&
                                       !words[no_sun] && (words[light_flags] & 256u);
        const bool reads_normals = (words[p + flags] & 512u) &&
                                   (vertex_normal_reads || bake_normal_reads);
        for (unsigned j = 0; j < n; ++j) {
            if (words[words[p + indices] + j] >= words[vertices] ||
                (reads_normals && words[words[p + normal_indices] + j] >= words[normals]))
                throw std::invalid_argument("Native alpha diagnostic source index outside model");
        }
    }
    const auto overlaps = [](const Range &a, const Range &b) {
        return a.first < b.second && b.first < a.second;
    };
    struct AccessRange {
        std::uint64_t first, end;
        bool writable;
    };
    std::vector<AccessRange> ordered;
    ordered.reserve(reads.size() + writes.size());
    for (const auto &read : reads)
        ordered.push_back({read.first, read.second, false});
    for (const auto &write : writes)
        ordered.push_back({write.first, write.second, true});
    std::sort(ordered.begin(), ordered.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    std::uint64_t read_end = 0, write_end = 0;
    bool alias = false;
    for (const auto &range : ordered) {
        if (range.first < write_end || (range.writable && range.first < read_end)) {
            alias = true;
            break;
        }
        auto &end = range.writable ? write_end : read_end;
        end = std::max(end, range.end);
    }
    if (!alias)
        return;
    // Invalid packets retain the original first-refusal ordering and reasons.
    // Valid packets avoid the quadratic write/source comparison entirely.
    for (unsigned i = 0; i < writes.size(); ++i) {
        for (const auto &read : reads)
            if (overlaps(writes[i], read))
                throw std::invalid_argument("Native alpha writable/source alias");
        for (unsigned j = 0; j < i; ++j)
            if (overlaps(writes[i], writes[j]))
                throw std::invalid_argument("Native alpha writable range alias");
    }
}
// Dense work tables span packet boundaries. Offsets are absolute arena words;
// every pointer inside a packet remains relative to its validated packet base.
struct BatchWorkItem {
    std::uint32_t packet_base, element;
};
static_assert(sizeof(BatchWorkItem) == 8);
struct BatchWork {
    std::array<std::vector<BatchWorkItem>, 4> passes;
    std::array<std::uint32_t, 4> offsets{};
    void clear() {
        for (auto &pass : passes)
            pass.clear();
        offsets = {};
    }
    void append(const std::vector<std::uint32_t> &words, std::uint32_t base) {
        // Fresh production packets already contain the authoritative native
        // prelude and zero status bookkeeping. Do not dispatch a no-op init.
        if (!words[native_inputs] || words[status] || words[fog_any] || words[last_polygon] ||
            words[fog_computed] || words[clip3d_used])
            passes[0].push_back({base, 0});
        if (!words[native_inputs]) {
            for (std::uint32_t i = 0; i < words[vertices]; ++i)
                passes[1].push_back({base, i});
            if (words[vertex_shading])
                for (std::uint32_t i = 0; i < words[normals]; ++i)
                    passes[1].push_back({base, i | 0x80000000u});
        }
        for (std::uint32_t i = 0; i < words[polygons]; ++i) {
            const auto polygon = words[polygon_offset] + polygon_words * i;
            const auto pass = (words[polygon + flags] & 255u) <= 4 ? 2 : 3;
            passes[pass].push_back({base, i});
        }
    }
    std::uint64_t layout(std::uint64_t first_word) {
        for (unsigned i = 0; i < passes.size(); ++i) {
            if (first_word > std::numeric_limits<std::uint32_t>::max() ||
                passes[i].size() > std::numeric_limits<std::uint32_t>::max())
                throw std::length_error("Native alpha work table exceeds word addressing");
            offsets[i] = std::uint32_t(first_word);
            first_word += 2 * std::uint64_t(passes[i].size());
        }
        return first_word;
    }
};

} // namespace cc::geometry::alpha
