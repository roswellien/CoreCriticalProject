#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace mw34::temporal {

// Portable C++17 temporal math shared by the C++20 Vulkan renderer and C++17
// mw3tests. Conventions for FidelityFX P2b temporal inputs (MW3-RE native):
// - Depth: R32_SFLOAT, reversed depth d = near_z / camera_z (near = 1.0,
//   clear/infinity = 0.0, finite far depth = near_z / far_clip). Native
//   far clipping does not remap the far plane to zero.
// - Jitter: render-only Halton(2, 3) centered at 0 in [-0.5, +0.5) internal
//   pixel units, applied via dynamic Vulkan viewport offset (+jx, +jy).
//   Phase length = ceil(8 * (output_width / internal_width)^2).
//   Pixel center (px + 0.5, py + 0.5) samples unjittered coordinate
//   (px + 0.5 - jx, py + 0.5 - jy).
// - Motion: RG32_SFLOAT, camera-only static-scenery motion in internal pixels,
//   X right, Y down: (prev_unjittered - curr_unjittered).
// - Validity: R8_UNORM, 1.0 (255) only for positively identified static native
//   terrain/scenery with a valid two-frame camera pair; 0.0 otherwise.

inline float halton(std::uint32_t index, std::uint32_t base) noexcept {
  float f = 1.0f;
  float r = 0.0f;
  std::uint32_t i = index;
  while (i > 0u) {
    f /= float(base);
    r += f * float(i % base);
    i /= base;
  }
  return r;
}

inline std::uint32_t jitter_phase_count(unsigned internal_width,
                                        unsigned output_width) noexcept {
  if (!internal_width || !output_width)
    return 8u;
  const double ratio = double(output_width) / double(internal_width);
  const double phases = std::ceil(8.0 * ratio * ratio);
  return static_cast<std::uint32_t>(std::max(1.0, phases));
}

inline std::array<float, 2> halton_jitter(std::uint32_t phase_index,
                                          std::uint32_t phase_count) noexcept {
  const std::uint32_t count = phase_count ? phase_count : 8u;
  const std::uint32_t wrapped = phase_index % count;
  return {halton(wrapped + 1u, 2u) - 0.5f, halton(wrapped + 1u, 3u) - 0.5f};
}

struct ViewMotionParams {
  std::array<float, 4> curr_to_prev0{};
  std::array<float, 4> curr_to_prev1{};
  std::array<float, 4> curr_to_prev2{};
  std::array<float, 4> prev_world_to_cam0{};
  std::array<float, 4> prev_world_to_cam1{};
  std::array<float, 4> prev_world_to_cam2{};
  std::array<float, 4> curr_proj{};     // fx_int, fy_int, cx_int, cy_int
  std::array<float, 4> prev_proj{};     // fx_int, fy_int, cx_int, cy_int
  std::array<float, 4> params{};        // near_z, far_clip, jitter_x, jitter_y
  std::array<std::uint32_t, 4> flags{}; // valid_pair, 0, 0, 0
};
static_assert(sizeof(ViewMotionParams) == 160);

struct TemporalMotionUniform {
  std::array<std::uint32_t, 4> extent{}; // internal_width, internal_height, 0, 0
  ViewMotionParams views[2]{};
};
static_assert(sizeof(TemporalMotionUniform) == 336);

// Composes prev_world_to_camera * curr_camera_to_world (both in GameZ
// row-vector 4x3 layout) in double precision into 3x4 dot-product rows so
// large world coordinates cancel before float shading on the GPU.
inline ViewMotionParams compose_view_motion_params(
    const std::array<float, 12> &curr_camera_to_world,
    const std::array<float, 12> &prev_world_to_camera,
    const std::array<float, 4> &curr_proj,
    const std::array<float, 4> &prev_proj,
    float near_z, float far_clip,
    std::array<float, 2> curr_jitter) noexcept {
  ViewMotionParams out{};
  if (curr_proj[0] == 0.f || curr_proj[1] == 0.f || prev_proj[0] == 0.f || prev_proj[1] == 0.f ||
      !(near_z > 0.f) || !(far_clip > near_z))
    return out;
  double a[4][3]{};
  double b[4][3]{};
  for (unsigned r = 0; r < 4; ++r) {
    for (unsigned c = 0; c < 3; ++c) {
      a[r][c] = double(curr_camera_to_world[r * 3 + c]);
      b[r][c] = double(prev_world_to_camera[r * 3 + c]);
    }
  }
  double m[3][4]{};
  for (unsigned k = 0; k < 3; ++k) {
    for (unsigned i = 0; i < 3; ++i) {
      double sum = 0.0;
      for (unsigned j = 0; j < 3; ++j)
        sum += a[i][j] * b[j][k];
      m[k][i] = sum;
    }
    double trans = b[3][k];
    for (unsigned j = 0; j < 3; ++j)
      trans += a[3][j] * b[j][k];
    m[k][3] = trans;
  }
  for (unsigned i = 0; i < 4; ++i) {
    out.curr_to_prev0[i] = float(m[0][i]);
    out.curr_to_prev1[i] = float(m[1][i]);
    out.curr_to_prev2[i] = float(m[2][i]);
    out.prev_world_to_cam0[i] = float(b[i][0]);
    out.prev_world_to_cam1[i] = float(b[i][1]);
    out.prev_world_to_cam2[i] = float(b[i][2]);
  }
  out.curr_proj = curr_proj;
  out.prev_proj = prev_proj;
  out.params = {near_z, far_clip, curr_jitter[0], curr_jitter[1]};
  out.flags = {1u, 0u, 0u, 0u};
  return out;
}

struct PixelMotionSample {
  float dx{};
  float dy{};
  bool valid{};
};

// CPU reference matching temporal_motion.comp for portable math verification.
inline PixelMotionSample evaluate_camera_motion(const ViewMotionParams &view,
                                                unsigned px, unsigned py,
                                                float reversed_depth) noexcept {
  if (!view.flags[0] || !(reversed_depth > 0.f) || !std::isfinite(reversed_depth))
    return {};
  const double z_curr = double(view.params[0]) / double(reversed_depth);
  if (!(z_curr > 0.0) || z_curr > double(view.params[1]) * 1.0001)
    return {};
  const double curr_u = double(px) + 0.5 - double(view.params[2]);
  const double curr_v = double(py) + 0.5 - double(view.params[3]);
  const double cx = (curr_u - double(view.curr_proj[2])) * z_curr / double(view.curr_proj[0]);
  const double cy = (curr_v - double(view.curr_proj[3])) * z_curr / double(view.curr_proj[1]);
  const double prev_x = double(view.curr_to_prev0[0]) * cx + double(view.curr_to_prev0[1]) * cy +
                        double(view.curr_to_prev0[2]) * z_curr + double(view.curr_to_prev0[3]);
  const double prev_y = double(view.curr_to_prev1[0]) * cx + double(view.curr_to_prev1[1]) * cy +
                        double(view.curr_to_prev1[2]) * z_curr + double(view.curr_to_prev1[3]);
  const double prev_z = double(view.curr_to_prev2[0]) * cx + double(view.curr_to_prev2[1]) * cy +
                        double(view.curr_to_prev2[2]) * z_curr + double(view.curr_to_prev2[3]);
  if (!(prev_z > 0.0) || !std::isfinite(prev_z))
    return {};
  const double prev_u = double(view.prev_proj[0]) * prev_x / prev_z + double(view.prev_proj[2]);
  const double prev_v = double(view.prev_proj[1]) * prev_y / prev_z + double(view.prev_proj[3]);
  const double dx = prev_u - curr_u;
  const double dy = prev_v - curr_v;
  if (!std::isfinite(dx) || !std::isfinite(dy))
    return {};
  return {float(dx), float(dy), true};
}

// CPU reference matching temporal_motion.comp's moving-object branch.
inline PixelMotionSample evaluate_object_motion(const ViewMotionParams &view,
                                                unsigned px, unsigned py,
                                                std::array<float, 3> prev_world) noexcept {
  if (!view.flags[0])
    return {};
  for (float coord : prev_world)
    if (!std::isfinite(coord))
      return {};
  const double curr_u = double(px) + 0.5 - double(view.params[2]);
  const double curr_v = double(py) + 0.5 - double(view.params[3]);
  const double prev_x = double(view.prev_world_to_cam0[0]) * double(prev_world[0]) +
                        double(view.prev_world_to_cam0[1]) * double(prev_world[1]) +
                        double(view.prev_world_to_cam0[2]) * double(prev_world[2]) +
                        double(view.prev_world_to_cam0[3]);
  const double prev_y = double(view.prev_world_to_cam1[0]) * double(prev_world[0]) +
                        double(view.prev_world_to_cam1[1]) * double(prev_world[1]) +
                        double(view.prev_world_to_cam1[2]) * double(prev_world[2]) +
                        double(view.prev_world_to_cam1[3]);
  const double prev_z = double(view.prev_world_to_cam2[0]) * double(prev_world[0]) +
                        double(view.prev_world_to_cam2[1]) * double(prev_world[1]) +
                        double(view.prev_world_to_cam2[2]) * double(prev_world[2]) +
                        double(view.prev_world_to_cam2[3]);
  if (!(prev_z > 0.0) || !std::isfinite(prev_z))
    return {};
  const double prev_u = double(view.prev_proj[0]) * prev_x / prev_z + double(view.prev_proj[2]);
  const double prev_v = double(view.prev_proj[1]) * prev_y / prev_z + double(view.prev_proj[3]);
  const double dx = prev_u - curr_u;
  const double dy = prev_v - curr_v;
  if (!std::isfinite(dx) || !std::isfinite(dy))
    return {};
  return {float(dx), float(dy), true};
}

} // namespace mw34::temporal
