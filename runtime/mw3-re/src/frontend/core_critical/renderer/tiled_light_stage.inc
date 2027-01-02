// renderer/tiled_light_stage.inc
#pragma once

#include "effect_lighting.hpp"
#include "frontend/sdl/log.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <stdexcept>

namespace mw34::tiled {

inline constexpr std::size_t tile_size = 16;
// light_cull_tiled.comp culls a block of this many tiles per side in one work group.
inline constexpr std::uint32_t group_tiles = 8;
// Work groups needed to cover `tiles` tiles along one axis.
inline constexpr std::uint32_t groups_for(std::uint32_t tiles) {
  return (tiles + group_tiles - 1) / group_tiles;
}
// Largest raster (render target, in pixels) a tiled view may cover. The raster is the
// window size times the supersampling grid, so it is larger than any monitor: 3440x1440
// with 2x1 SSAA is 6880x1440. The largest raster the renderer makes is the 7680x4320
// output limit (checked in vk_scene.hpp) with 2x2 SSAA, which is 15360x8640, so 16384
// per side leaves room for every real raster. These only stop absurd input; the memory
// a view may use is bounded separately by ViewBudget, and a view that does not fit
// there is shaded with every light instead of losing its lights.
inline constexpr std::size_t max_width = 16384;
inline constexpr std::size_t max_height = 16384;
// Lights per tile list: the frame's effect light limit (#913).
inline constexpr std::size_t capacity = mw34::effects::capacity;
inline constexpr std::size_t words_per_tile = capacity + 1;  // the count, then the indices
inline constexpr std::size_t max_views = 64;

// Admission and upload must use the same aligned aggregate storage budget.
// Failed reservations leave both counters intact, including at integer limits.
struct ViewBudget {
  uint64_t range{};
  uint64_t alignment{};
  uint64_t used{};
  std::size_t views{};

  [[nodiscard]] std::optional<uint64_t> reserve(uint64_t length) {
    if (!alignment || views >= max_views || used > range)
      return std::nullopt;
    const auto remainder = used % alignment;
    const auto padding = remainder ? alignment - remainder : 0;
    if (padding > range - used)
      return std::nullopt;
    const auto offset = used + padding;
    if (length > range - offset)
      return std::nullopt;
    used = offset + length;
    ++views;
    return offset;
  }
};

struct alignas(16) View {
  std::array<float, 12> camera{};
  std::array<float, 4> projection{};
  // Nearest and farthest depth, then the frame's wrap_rounding (camera-space units); w unused.
  std::array<float, 4> depth{};
  std::array<uint32_t, 4> extent{};
};

static_assert(sizeof(View) == 96, "View ABI size mismatch");
static_assert(offsetof(View, projection) == 48, "View projection offset mismatch");
static_assert(offsetof(View, depth) == 64, "View depth offset mismatch");
static_assert(offsetof(View, extent) == 80, "View extent offset mismatch");

inline View make_view(const std::array<float, 12> &camera, const std::array<float, 4> &projection,
                      float near_z, float far_z, uint32_t width, uint32_t height) {
  for (float v : camera) {
    if (!std::isfinite(v) || std::abs(v) > 1e6f) {
      throw std::invalid_argument("camera contains non-finite value");
    }
  }
  for (float v : projection) {
    if (!std::isfinite(v) || std::abs(v) > 1e6f) {
      throw std::invalid_argument("projection contains non-finite value");
    }
  }
  if (!std::isfinite(near_z) || !std::isfinite(far_z) || far_z > 1e6f) {
    throw std::invalid_argument("depth bounds must be finite");
  }
  if (width == 0 || height == 0 || width > max_width || height > max_height) {
    throw std::invalid_argument("raster width/height out of bounds");
  }
  if (near_z <= 0.0f || far_z <= near_z) {
    throw std::invalid_argument("invalid depth bounds");
  }
  if (projection[0] == 0.0f || projection[1] == 0.0f) {
    throw std::invalid_argument("projection ax/ay must be nonzero");
  }

  const float tol = 1e-3f;
  const float r0x = camera[0], r0y = camera[1], r0z = camera[2];
  const float r1x = camera[4], r1y = camera[5], r1z = camera[6];
  const float r2x = camera[8], r2y = camera[9], r2z = camera[10];

  auto len = [](float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); };
  auto dot = [](float ax, float ay, float az, float bx, float by, float bz) {
    return ax * bx + ay * by + az * bz;
  };

  if (std::abs(len(r0x, r0y, r0z) - 1.0f) > tol) {
    throw std::invalid_argument("camera rotation row 0 not unit length");
  }
  if (std::abs(len(r1x, r1y, r1z) - 1.0f) > tol) {
    throw std::invalid_argument("camera rotation row 1 not unit length");
  }
  if (std::abs(len(r2x, r2y, r2z) - 1.0f) > tol) {
    throw std::invalid_argument("camera rotation row 2 not unit length");
  }
  if (std::abs(dot(r0x, r0y, r0z, r1x, r1y, r1z)) > tol) {
    throw std::invalid_argument("camera rotation rows 0 and 1 not perpendicular");
  }
  if (std::abs(dot(r0x, r0y, r0z, r2x, r2y, r2z)) > tol) {
    throw std::invalid_argument("camera rotation rows 0 and 2 not perpendicular");
  }
  if (std::abs(dot(r1x, r1y, r1z, r2x, r2y, r2z)) > tol) {
    throw std::invalid_argument("camera rotation rows 1 and 2 not perpendicular");
  }

  const float det = (r0x * (r1y * r2z - r1z * r2y) - r0y * (r1x * r2z - r1z * r2x) +
                     r0z * (r1x * r2y - r1y * r2x));
  if (std::abs(det) < 1e-3f) {
    throw std::invalid_argument("camera rotation has unsupported scale");
  }

  View v{};
  v.camera = camera;
  v.projection = projection;
  v.depth[0] = near_z;
  v.depth[1] = far_z;
  v.extent[0] = width;
  v.extent[1] = height;
  v.extent[2] = static_cast<uint32_t>((width + 15) / 16);
  v.extent[3] = static_cast<uint32_t>((height + 15) / 16);
  return v;
}

inline uint64_t bytes(const View &v) {
  return static_cast<uint64_t>(v.extent[2]) * static_cast<uint64_t>(v.extent[3]) *
         static_cast<uint64_t>(words_per_tile) * static_cast<uint64_t>(4);
}

inline void validate_lights(const effects::Uniform &u) {
  if (!std::isfinite(u.params[0])) {
    throw std::invalid_argument("light count must be finite");
  }
  const float cf = u.params[0];
  if (cf < 0.0f || cf > static_cast<float>(capacity) || std::floor(cf) != cf) {
    throw std::invalid_argument("light count out of range or non-integral");
  }
  const uint32_t count = static_cast<uint32_t>(cf);
  for (uint32_t i = 0; i < count; ++i) {
    const auto &start = u.lights[i].start;
    const auto &end = u.lights[i].end;
    const auto &color = u.lights[i].color;
    const float kind = end[3];

    for (float v : start) {
      if (!std::isfinite(v) || std::abs(v) > 1e6f) {
        throw std::invalid_argument("light start contains non-finite value");
      }
    }
    for (float v : end) {
      if (!std::isfinite(v) || std::abs(v) > 1e6f) {
        throw std::invalid_argument("light end contains non-finite value");
      }
    }
    for (float v : color) {
      if (!std::isfinite(v) || std::abs(v) > 1e6f) {
        throw std::invalid_argument("light color contains non-finite value");
      }
    }
    if (start[3] <= 0.0f) {
      throw std::invalid_argument("light radius must be positive");
    }
    if (kind != 0.0f && kind != 1.0f && kind != 2.0f) {
      throw std::invalid_argument("light kind must be 0, 1, or 2");
    }
    if (kind == 0.0f) {
      if (end[0] != start[0] || end[1] != start[1] || end[2] != start[2]) {
        throw std::invalid_argument("legacy point light end.xyz must equal start.xyz");
      }
    }
  }
}

using Mat34 = std::array<float, 12>;

// A bad affine transform only disables tiled-light culling for its draw. Keep
// the report state per renderer so repeated degenerate draws cannot flood logs.
template <typename CameraBuilder, typename Reporter>
[[nodiscard]] inline bool try_affine_camera_or_all_lights(
    Mat34 &camera, unsigned &draw_view, unsigned all_effect_lights,
    bool &fallback_reported, CameraBuilder &&build_camera, Reporter &&report) {
  try {
    camera = build_camera();
    return true;
  } catch (const std::exception &error) {
    draw_view = all_effect_lights;
    if (!fallback_reported) {
      report(error.what());
      fallback_reported = true;
    }
    return false;
  } catch (...) {
    draw_view = all_effect_lights;
    if (!fallback_reported) {
      report("non-standard affine exception");
      fallback_reported = true;
    }
    return false;
  }
}

// Row-major 3x4 affine: [ r00 r01 r02 tx ; r10 r11 r12 ty ; r20 r21 r22 tz ]
// index = row*4 + col

namespace detail {

constexpr float kEps = 1e-12f;
constexpr float kMax = 1e6f;

[[nodiscard]] inline bool finite_all(const Mat34 &m) noexcept {
  for (float v : m)
    if (!std::isfinite(v))
      return false;
  return true;
}

[[nodiscard]] inline bool bounded_all(const Mat34 &m) noexcept {
  for (float v : m)
    if (std::abs(v) > kMax)
      return false;
  return true;
}

[[nodiscard]] inline bool valid_result(const Mat34 &m) noexcept {
  return finite_all(m) && bounded_all(m);
}

} // namespace detail

// Inverse of a 3x4 affine matrix (world->camera or model->world).
// Uses double-precision 3x3 cofactor inverse for the rotation/scale block.
// Rejects non-finite inputs or |det| < 1e-12.
// translation = -Rinv * t
[[nodiscard]] inline Mat34 inverse_affine(const Mat34 &m) {
  if (!detail::finite_all(m))
    throw std::invalid_argument("inverse_affine: non-finite input");

  const double r00 = m[0], r01 = m[1], r02 = m[2];
  const double r10 = m[4], r11 = m[5], r12 = m[6];
  const double r20 = m[8], r21 = m[9], r22 = m[10];
  const double tx = m[3], ty = m[7], tz = m[11];

  // Cofactors of the 3x3 block
  const double c00 = r11 * r22 - r12 * r21;
  const double c01 = -(r10 * r22 - r12 * r20);
  const double c02 = r10 * r21 - r11 * r20;
  const double c10 = -(r01 * r22 - r02 * r21);
  const double c11 = r00 * r22 - r02 * r20;
  const double c12 = -(r00 * r21 - r01 * r20);
  const double c20 = r01 * r12 - r02 * r11;
  const double c21 = -(r00 * r12 - r02 * r10);
  const double c22 = r00 * r11 - r01 * r10;

  const double det = r00 * c00 + r01 * c01 + r02 * c02;
  if (!std::isfinite(det) || std::abs(det) < 1e-12)
    throw std::invalid_argument("inverse_affine: singular or non-finite determinant");

  const double inv_det = 1.0 / det;

  // Inverse 3x3 (cofactor transpose * inv_det)
  const double i00 = c00 * inv_det;
  const double i01 = c10 * inv_det;
  const double i02 = c20 * inv_det;
  const double i10 = c01 * inv_det;
  const double i11 = c11 * inv_det;
  const double i12 = c21 * inv_det;
  const double i20 = c02 * inv_det;
  const double i21 = c12 * inv_det;
  const double i22 = c22 * inv_det;

  // translation = -Rinv * t
  const double ntx = -(i00 * tx + i01 * ty + i02 * tz);
  const double nty = -(i10 * tx + i11 * ty + i12 * tz);
  const double ntz = -(i20 * tx + i21 * ty + i22 * tz);

  Mat34 out{};
  out[0] = static_cast<float>(i00);
  out[1] = static_cast<float>(i01);
  out[2] = static_cast<float>(i02);
  out[3] = static_cast<float>(ntx);
  out[4] = static_cast<float>(i10);
  out[5] = static_cast<float>(i11);
  out[6] = static_cast<float>(i12);
  out[7] = static_cast<float>(nty);
  out[8] = static_cast<float>(i20);
  out[9] = static_cast<float>(i21);
  out[10] = static_cast<float>(i22);
  out[11] = static_cast<float>(ntz);

  if (!detail::valid_result(out))
    throw std::overflow_error("inverse_affine: result out of bounds");

  return out;
}

// Compose two affine matrices: returns a * b (apply b first, then a).
// world->camera = modelcamera * inverse(modelworld)
[[nodiscard]] inline Mat34 compose_affine(const Mat34 &a, const Mat34 &b) {
  if (!detail::finite_all(a) || !detail::finite_all(b))
    throw std::invalid_argument("compose_affine: non-finite input");

  Mat34 out{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      const double s = static_cast<double>(a[r * 4 + 0]) * b[c] +
                       static_cast<double>(a[r * 4 + 1]) * b[4 + c] +
                       static_cast<double>(a[r * 4 + 2]) * b[8 + c];
      out[r * 4 + c] = static_cast<float>(s);
    }
    const double s = static_cast<double>(a[r * 4 + 0]) * b[3] +
                     static_cast<double>(a[r * 4 + 1]) * b[7] +
                     static_cast<double>(a[r * 4 + 2]) * b[11] + static_cast<double>(a[r * 4 + 3]);
    out[r * 4 + 3] = static_cast<float>(s);
  }

  if (!detail::valid_result(out))
    throw std::overflow_error("compose_affine: result out of bounds");

  return out;
}

// Admit only the original camera composition. Bound float32 dot-product rounding
// by its absolute terms, so cancellation at large world coordinates is safe while
// a billboard's altered orientation still uses its reconstructed camera.
[[nodiscard]] inline bool matches_model_camera(const Mat34 &world_to_camera,
                                               const Mat34 &model_to_world,
                                               const Mat34 &model_to_camera) noexcept {
  if (!detail::valid_result(world_to_camera) || !detail::finite_all(model_to_world) ||
      !detail::finite_all(model_to_camera))
    return false;
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned col = 0; col < 4; ++col) {
      double expected = col == 3 ? world_to_camera[row * 4 + 3] : 0;
      double magnitude = std::abs(expected);
      for (unsigned k = 0; k < 3; ++k) {
        const double term = double(world_to_camera[row * 4 + k]) * model_to_world[k * 4 + col];
        expected += term;
        magnitude += std::abs(term);
      }
      const double tolerance = 8.0 * 0x1p-23 * magnitude;
      if (!std::isfinite(expected) || std::abs(expected) > 1e6 ||
          std::abs(expected - model_to_camera[row * 4 + col]) > tolerance)
        return false;
    }
  }
  return true;
}

// The world-to-camera matrix without the move the game makes to draw a repeated map block
// (platform::ProducerView::wrap_offset). Undoing it gives every block the scene's one camera.
[[nodiscard]] inline Mat34 without_wrap(Mat34 world_to_camera, const float (&wrap_offset)[3]) {
  for (unsigned row = 0; row < 3; ++row) {
    double translation = world_to_camera[row * 4 + 3];
    for (unsigned axis = 0; axis < 3; ++axis)
      translation += double(world_to_camera[row * 4 + axis]) * wrap_offset[axis];
    world_to_camera[row * 4 + 3] = float(translation);
  }
  return world_to_camera;
}

// The most one axis of the camera's translation can be off by float32 rounding, when the
// numbers it was computed from add up to `magnitude`.
[[nodiscard]] inline double translation_rounding(double magnitude) noexcept {
  return 8.0 * 0x1p-23 * magnitude;
}

// How far without_wrap can leave a camera from the scene's own. Take the largest of a frame's
// draws and store it in every View's depth[2]: one value for the whole frame keeps the sharing
// independent of draw order, and light_cull_tiled.comp widens every light by it.
[[nodiscard]] inline float wrap_rounding(const float (&wrap_offset)[3]) noexcept {
  double distance = 0;
  for (float axis : wrap_offset)
    distance += std::abs(double(axis));
  return float(translation_rounding(distance));
}

// Whether two draws can use the same light lists. Everything must be equal except the
// camera's translation, which may differ by float32 rounding: each repeated map block gets
// its own rounding when its move is undone. The culling shader widens every light by more.
[[nodiscard]] inline bool same_view(const View &a, const View &b) noexcept {
  if (a.projection != b.projection || a.depth != b.depth || a.extent != b.extent)
    return false;
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned column = 0; column < 3; ++column)
      if (a.camera[row * 4 + column] != b.camera[row * 4 + column])
        return false;
  }
  double magnitude = 0;
  for (unsigned row = 0; row < 3; ++row)
    magnitude += std::max(std::abs(double(a.camera[row * 4 + 3])),
                          std::abs(double(b.camera[row * 4 + 3])));
  const double tolerance = a.depth[2] + translation_rounding(magnitude);
  for (unsigned row = 0; row < 3; ++row)
    if (std::abs(double(a.camera[row * 4 + 3]) - b.camera[row * 4 + 3]) > tolerance)
      return false;
  return true;
}

inline View draw_view(const Mat34 &camera, const std::array<float, 6> &p, unsigned width,
                      unsigned height, unsigned raster_width, unsigned raster_height);

// draw_view for one draw. Contract for a malformed per-draw projection (e.g. a zero
// focal length): the draw is drawn without local effect lights (sun and ambient still
// apply), with a bounded warning (once per renderer), and the game never ends over
// it. This is deliberate: a malformed projection is broken input and no lighting can
// be exact from it (every-light shading would still place lights through it).
// A raster larger than max_width x max_height takes the same path, so the warning
// names the reason and the raster size as well as the projection.
// Returns whether `view` was built; otherwise `draw_view_index` = `no_effect_lights`.
inline bool try_draw_view_or_no_effect_lights(View &view, unsigned &draw_view_index,
                                              unsigned no_effect_lights, bool &fallback_reported,
                                              const Mat34 &camera, const std::array<float, 6> &p,
                                              unsigned width, unsigned height,
                                              unsigned raster_width, unsigned raster_height) {
  try {
    view = draw_view(camera, p, width, height, raster_width, raster_height);
    return true;
  } catch (const std::exception &error) {
    // draw_view and make_view throw only std::invalid_argument today; any exception
    // here still costs only this draw's effect lights, never the frame.
    draw_view_index = no_effect_lights;
    if (!fallback_reported) {
      MW3_LOG(W,
                   "Tiled lights: warning: a draw's light view is unusable (%s; raster %ux%u, "
                   "near %g ax %g ay %g); it gets no effect lights (logged once)\n",
                   error.what(), raster_width, raster_height, double(p[0]), double(p[1]),
                   double(p[2]));
      fallback_reported = true;
    }
    return false;
  }
}

inline View draw_view(const Mat34 &camera, const std::array<float, 6> &p, unsigned width,
                      unsigned height, unsigned raster_width, unsigned raster_height) {
  if (!width || !height)
    throw std::invalid_argument("Tiled camera has zero guest extent");
  for (float v : p)
    if (!std::isfinite(v) || std::abs(v) > 1e6f)
      throw std::invalid_argument("Tiled native projection outside supported range");
  const double sx = double(raster_width) / width, sy = double(raster_height) / height;
  return make_view(camera,
                   {float(double(p[1]) * p[0] * sx), float(double(p[2]) * p[0] * sy),
                    float((double(p[3]) + .5) * sx), float((double(p[4]) + .5) * sy)},
                   p[0], p[5], raster_width, raster_height);
}
} // namespace mw34::tiled
