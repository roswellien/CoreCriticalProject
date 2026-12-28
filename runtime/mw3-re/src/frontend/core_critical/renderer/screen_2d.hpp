#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace cc::geometry {

// Compact GPU-expanded screen-2D primitive kinds (#598).
// Expanded directly in screen_2d.vert via per-instance vertex input
// (VK_VERTEX_INPUT_RATE_INSTANCE) so partial/gpu modes avoid CPU-built
// per-draw TLVertex lists.
enum class Screen2DKind : std::uint32_t {
    rect = 0,
    quad = 1,
    stroke_segment = 2,
    stroke_circle = 3,
};

// Low byte of Screen2DRecord::kind_flags stores Screen2DKind; upper bits store
// primitive-specific flags.
inline constexpr std::uint32_t kScreen2DKindMask = 0xffu;
inline constexpr std::uint32_t kScreen2DStrokeStartCap = 1u << 8;
inline constexpr std::uint32_t kScreen2DStrokeEndCap = 1u << 9;
inline constexpr std::uint32_t kScreen2DStrokeClosed = 1u << 10;
inline constexpr std::uint32_t kScreen2DCircleStart = 1u << 11;
// Every core/feather corner is inside the logical clip. The producer has already
// charged the exact reference strip budgets; clipping and unused fan slots can go.
inline constexpr std::uint32_t kScreen2DStrokeUnclipped = 1u << 12;

// Fixed 64-byte per-primitive record uploaded through the scene's existing
// staging-budget and lifetime path. Holds plain values only; never pointers.
struct Screen2DRecord {
    // rect:           data0={x0, y0, x1, y1}, data1={z, rhw, 0, 0}, data2={0, 0, 0, 0}
    // quad:           data0={x0, y0, x1, y1}, data1={x2, y2, x3, y3}, data2={z0, z1, z2, z3}
    // stroke_segment: data0={x0, y0, x1, y1}, data1={m0x, m0y, m1x, m1y},
    //                 data2={feather, dir_x, dir_y, single_line_length}
    // stroke_circle:  data0={cx, cy, radius, feather}, data1={cos0, sin0, cos1, sin1}, data2={ring, 0, 0, 0}
    float data0[4]{};
    float data1[4]{};
    float data2[4]{};
    std::uint32_t diffuse{};
    std::uint32_t specular{};
    std::uint32_t kind_flags{};
    std::uint32_t segment_count{}; // segment: remaining run; circle: segments per ring (multiple of 4)
};
static_assert(sizeof(Screen2DRecord) == 64, "Screen2DRecord must be 64 bytes");
static_assert(std::is_trivially_copyable_v<Screen2DRecord>,
              "Screen2DRecord must be trivially copyable");

// Bounded per-scene primitive limit so runaway 2D submissions cannot exhaust
// host staging or GPU vertex-buffer memory.
inline constexpr std::size_t kMaxScreen2DPrimitivesPerScene = 65536;

// Optional logical-pixel clip rectangle (exclusive right/bottom, matching
// GpuHud::StrokeClip). Clipped in logical space before projection; the producer
// scissor remains independent.
struct Screen2DClip {
    bool active{};
    std::int32_t left{};
    std::int32_t top{};
    std::int32_t right{};
    std::int32_t bottom{};
};

inline constexpr bool operator==(const Screen2DClip &left, const Screen2DClip &right) noexcept {
    if (!left.active && !right.active)
        return true;
    return left.active == right.active && left.left == right.left && left.top == right.top &&
           left.right == right.right && left.bottom == right.bottom;
}

inline constexpr bool operator!=(const Screen2DClip &left, const Screen2DClip &right) noexcept {
    return !(left == right);
}

// Outcome of Render3D::submit_screen_2d().
enum class Screen2DSubmission : std::uint8_t {
    unsupported = 0, // Renderer does not support GPU 2D or mode is legacy/cpu_reference.
    submitted = 1,   // Accepted onto the GPU 2D path (counted in GPU stats, never CPU census).
    fallback = 2,    // Partial-mode fallback (buffer full or unavailable); caller uses CPU TL path.
};

// Per-family GPU screen-2D counters reported in cc::geometry::Statistics.
struct Screen2DStatistics {
    std::uint64_t canvas_rectangles{};
    std::uint64_t canvas_strokes{};
    std::uint64_t hud_panels{};
    std::uint64_t tint_quads{};
    std::uint64_t total_primitives{};
    std::uint64_t batches{};
    std::uint64_t fallbacks{};
};

inline constexpr Screen2DKind screen_2d_kind(const Screen2DRecord &record) noexcept {
    return static_cast<Screen2DKind>(record.kind_flags & kScreen2DKindMask);
}

inline constexpr std::uint32_t screen_2d_vertex_count(Screen2DKind kind,
                                                      std::uint32_t /*segment_count*/ = 0,
                                                      std::uint32_t flags = 0) noexcept {
    switch (kind) {
    case Screen2DKind::rect:
    case Screen2DKind::quad:
        return 6u;
    case Screen2DKind::stroke_segment:
        // Each of ten source triangles can clip to a seven-corner polygon:
        // five fan triangles. Unused shader slots emit degenerate triangles.
        return (flags & kScreen2DStrokeUnclipped) != 0 ? 30u : 150u;
    case Screen2DKind::stroke_circle:
        return (flags & kScreen2DStrokeUnclipped) != 0 ? 6u : 30u;
    }
    return 0u;
}

} // namespace cc::geometry
