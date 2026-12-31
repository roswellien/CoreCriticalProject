#pragma once
// GPU cockpit canopy droplet constants, ABI structs and pure helpers (#1148).
// Kept header-only so both the Vulkan renderer and adapter checks share the
// exact same layout and sanitization rules.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "platform/render3d.h"

namespace mw34::world_rain {

inline constexpr std::uint32_t kCanopyWidth = 768u;
inline constexpr std::uint32_t kCanopyMinHeight = 192u;
inline constexpr std::uint32_t kCanopyMaxHeight = 640u;
inline constexpr std::uint32_t kCanopyRenderScale = 2u;
inline constexpr std::uint32_t kCanopyMaxDrops = 4000u;
inline constexpr std::uint32_t kCanopyDropCapacity = 4608u;
inline constexpr std::uint32_t kCanopyCellSize = 16u;
inline constexpr std::uint32_t kCanopyGridCols = kCanopyWidth / kCanopyCellSize;
inline constexpr std::uint32_t kCanopyMaxGridRows = kCanopyMaxHeight / kCanopyCellSize;
inline constexpr std::uint32_t kCanopyMaxGridCells = kCanopyGridCols * kCanopyMaxGridRows;
inline constexpr std::uint32_t kCanopyCellMaxDrops = 32u;
inline constexpr std::uint32_t kCanopyHistBins = 64u;
inline constexpr float kCanopyMaxStepSeconds = 0.1f;

// Sub-pass selector shared with shaders/canopy_common.glsl.
inline constexpr std::uint32_t kCanopyPassClearGrid = 0u;
inline constexpr std::uint32_t kCanopyPassSpawn = 1u;
inline constexpr std::uint32_t kCanopyPassBinCenter = 2u;
inline constexpr std::uint32_t kCanopyPassMergeFind = 3u;
inline constexpr std::uint32_t kCanopyPassMergeApply = 4u;
inline constexpr std::uint32_t kCanopyPassMove = 5u;
inline constexpr std::uint32_t kCanopyPassPrepRenderGrid = 6u;
inline constexpr std::uint32_t kCanopyPassCapAndBinRender = 7u;
inline constexpr std::uint32_t kCanopyPassCopyBack = 8u;

// Immutable per-scene snapshot of one cockpit canopy update carried on vk::Scene.
struct CanopySceneUpdate {
  bool active{};
  float dt{};
  float intensity{};
  float forward{};
  float turn{};
  float aspect{2.4f};
  std::uint32_t reset{};
  std::uint32_t seed{0x9e3779b9U};
  std::uint32_t step_index{};
};

// Matches CanopyPush in shaders/canopy_common.glsl.
struct CanopyPush {
  float dt;
  float rain;
  float speed;
  float turn;
  std::uint32_t field_w;
  std::uint32_t field_h;
  std::uint32_t grid_cols;
  std::uint32_t grid_rows;
  std::uint32_t seed;
  std::uint32_t step_index;
  std::uint32_t reset;
  std::uint32_t pass_mode;
};
static_assert(sizeof(CanopyPush) == 48);
static_assert(offsetof(CanopyPush, field_w) == 16);
static_assert(offsetof(CanopyPush, seed) == 32);
static_assert(offsetof(CanopyPush, pass_mode) == 44);

// Matches CanopyDrop in shaders/canopy_common.glsl.
struct CanopyDropGpu {
  float x, y, r, vx, vy, travel;
  std::uint32_t seed, flags;
};
static_assert(sizeof(CanopyDropGpu) == 32);

// Matches CanopyScratch in shaders/canopy_common.glsl.
struct CanopyScratchGpu {
  std::uint32_t count;
  std::uint32_t next_count;
  std::uint32_t cut_bin;
  std::uint32_t cut_allow;
  std::uint32_t cut_taken;
  std::uint32_t pad0;
  std::uint32_t pad1;
  std::uint32_t pad2;
  std::uint32_t hist[kCanopyHistBins];
  std::int32_t merge_target[kCanopyDropCapacity];
  std::uint32_t cell_counts[kCanopyMaxGridCells];
  std::uint32_t cell_indices[kCanopyMaxGridCells * kCanopyCellMaxDrops];
};
static_assert(offsetof(CanopyScratchGpu, hist) == 32);
static_assert(offsetof(CanopyScratchGpu, merge_target) == 32 + kCanopyHistBins * 4);
static_assert(sizeof(CanopyScratchGpu) == 272160);

// Field height in simulated pixels, matching mech3::CanopyField::set_aspect.
inline std::uint32_t canopy_field_height(float aspect) {
  const float safe_aspect = (std::isfinite(aspect) && aspect > 0.5f) ? aspect : 0.5f;
  const long rounded = std::lround(double(kCanopyWidth) / double(safe_aspect));
  return static_cast<std::uint32_t>(
      std::clamp<long>(rounded, long(kCanopyMinHeight), long(kCanopyMaxHeight)));
}

inline CanopySceneUpdate sanitize_canopy_update(const ::platform::Render3D::CanopyUpdate &in) {
  CanopySceneUpdate out{};
  out.active = true;
  out.dt = std::isfinite(in.dt) ? std::clamp(in.dt, 0.0f, kCanopyMaxStepSeconds) : 0.0f;
  out.intensity = std::isfinite(in.intensity) ? std::clamp(in.intensity, 0.0f, 1.0f) : 0.0f;
  out.forward = std::isfinite(in.forward) ? std::max(in.forward, 0.0f) : 0.0f;
  out.turn = std::isfinite(in.turn) ? std::clamp(in.turn, -10.0f, 10.0f) : 0.0f;
  out.aspect = (std::isfinite(in.aspect) && in.aspect > 0.0f) ? in.aspect : 2.4f;
  out.reset = in.reset ? 1u : 0u;
  out.seed = in.seed ? in.seed : 0x9e3779b9U;
  out.step_index = in.step_index;
  return out;
}

}  // namespace mw34::world_rain
