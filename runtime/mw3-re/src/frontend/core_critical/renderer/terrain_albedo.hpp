#pragma once
#include "campaign_environment_policy.hpp"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string_view>

namespace mw34::sun {

// Keep the identity gate shared with the device-free checks: pack sky settings
// must never reopen the three sealed installations.
inline bool hemisphere_mission_requested(bool requested, bool profile_active,
                                          std::string_view mission_id) {
  return requested && profile_active && !campaign::sealed_mission(mission_id);
}

// Producer-owned mission measurement. Texture handles own no pixels here;
// freeze borrows each contributing texture only while computing its mean.
class TerrainAlbedo {
public:
  // Squared world units: a 10-by-10 patch rejects tiny isolated triangles.
  // Partition cell dimensions are mission data, so this is a fixed area floor.
  static constexpr double minimum_area = 100.;

  void add_triangle(int texture, const std::array<float, 3> &first,
                    const std::array<float, 3> &second,
                    const std::array<float, 3> &third) {
    if (frozen_)
      return;
    std::array<double, 3> first_edge{}, second_edge{};
    for (unsigned axis = 0; axis < 3; ++axis) {
      first_edge[axis] = double(second[axis]) - first[axis];
      second_edge[axis] = double(third[axis]) - first[axis];
    }
    const std::array<double, 3> face_normal{
        first_edge[1] * second_edge[2] - first_edge[2] * second_edge[1],
        first_edge[2] * second_edge[0] - first_edge[0] * second_edge[2],
        first_edge[0] * second_edge[1] - first_edge[1] * second_edge[0]};
    const double normal_length = std::sqrt(face_normal[0] * face_normal[0] +
        face_normal[1] * face_normal[1] + face_normal[2] * face_normal[2]);
    if (!std::isfinite(normal_length) || normal_length <= 0. ||
        face_normal[1] / normal_length <= .7)
      return;
    const double projected_area = face_normal[1] * .5;
    projected_areas_[texture] += projected_area;
    total_area_ += projected_area;
  }

  template <class TexturePixels> bool freeze(TexturePixels pixels) {
    if (frozen_)
      return false;
    ++frames_;
    if (total_area_ <= minimum_area)
      return false;
    std::array<double, 3> weighted_colour{};
    // A texture released since it was drawn has no texels left. Leave it out
    // rather than fail: a failure here would repeat on every later frame.
    double measured_area = 0.;
    for (const auto &[texture, projected_area] : projected_areas_) {
      const auto &texels = pixels(texture);
      if (texels.empty())
        continue;
      measured_area += projected_area;
      std::array<double, 3> linear_sum{};
      for (std::uint32_t texel : texels) {
        for (unsigned channel = 0; channel < 3; ++channel) {
          // Texture::pixels is RGBA8 in byte order. Average reflected energy
          // in linear space; alpha describes coverage, not surface albedo.
          const double srgb = double((texel >> (8 * channel)) & 255u) / 255.;
          const double linear = srgb <= .04045 ? srgb / 12.92 :
              std::pow((srgb + .055) / 1.055, 2.4);
          linear_sum[channel] += linear;
        }
      }
      const double texture_weight = projected_area / double(texels.size());
      for (unsigned channel = 0; channel < 3; ++channel)
        weighted_colour[channel] += linear_sum[channel] * texture_weight;
    }
    if (measured_area <= minimum_area)
      return false;
    for (unsigned channel = 0; channel < 3; ++channel)
      albedo_[channel] = float(weighted_colour[channel] / measured_area);
    frozen_ = true;
    return true;
  }

  bool frozen() const { return frozen_; }
  const std::array<float, 3> &albedo() const { return albedo_; }
  double area() const { return total_area_; }
  std::size_t texture_count() const { return projected_areas_.size(); }
  unsigned frames() const { return frames_; }

private:
  std::map<int, double> projected_areas_;
  double total_area_{};
  std::array<float, 3> albedo_{};
  bool frozen_{};
  unsigned frames_{};
};

} // namespace mw34::sun
