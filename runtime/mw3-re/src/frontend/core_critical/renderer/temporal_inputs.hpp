#pragma once

#include "camera_history.hpp"
#include "temporal_math.hpp"

#include <array>
#include <bit>

namespace mw34::temporal {

inline std::array<float, 4> internal_projection(const Snapshot &snap,
                                                unsigned internal_width,
                                                unsigned internal_height) noexcept {
  const auto &canvas =
      (snap.canvas_rect[2] && snap.canvas_rect[3]) ? snap.canvas_rect : snap.viewport_rect;
  if (!canvas[2] || !canvas[3] || !internal_width || !internal_height)
    return {};
  const double sx = double(internal_width) / double(canvas[2]);
  const double sy = double(internal_height) / double(canvas[3]);
  return {float(double(snap.projection[1]) * sx),
          float(double(snap.projection[2]) * sy),
          float((double(snap.projection[3]) - double(canvas[0])) * sx),
          float((double(snap.projection[4]) - double(canvas[1])) * sy)};
}

inline ViewMotionParams build_view_motion_params(const Pair &pair,
                                                 unsigned internal_width,
                                                 unsigned internal_height) noexcept {
  if (!pair.valid() || !pair.current || !pair.previous || !internal_width || !internal_height)
    return {};
  const auto &curr = *pair.current;
  const auto &prev = *pair.previous;
  const auto curr_proj = internal_projection(curr, internal_width, internal_height);
  const auto prev_proj = internal_projection(prev, internal_width, internal_height);
  std::array<float, 12> curr_c2w{};
  std::array<float, 12> prev_w2c{};
  for (unsigned i = 0; i < 12; ++i) {
    curr_c2w[i] = std::bit_cast<float>(curr.camera[i]);
    prev_w2c[i] = std::bit_cast<float>(prev.inverse[i]);
  }
  return compose_view_motion_params(curr_c2w, prev_w2c, curr_proj, prev_proj,
                                    curr.projection[0], curr.far_clip, curr.jitter);
}

} // namespace mw34::temporal
