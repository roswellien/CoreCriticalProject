#pragma once
#include "campaign_environment_policy.hpp"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string_view>
#include <utility>

namespace mw34::sun {

// Keep the identity gate shared with the device-free checks: pack sky settings
// must never reopen the three sealed installations.
inline bool hemisphere_mission_requested(bool requested, bool profile_active,
                                          std::string_view mission_id) {
  return requested && profile_active && !campaign::sealed_mission(mission_id);
}

// The native model path reverses the strip's vertices. Even-length strips
// then have the opposite winding from the split triangles in gmod_draw.
inline std::array<int, 3> native_strip_triangle(int index, int vertex_count) {
  const int swap = (index + (vertex_count % 2 == 0)) & 1;
  return {index + swap, index + 1 - swap, index + 2};
}

// Keep one scene's worth of projected area and freeze the first usable
// measurement for the mission. A slot and upload version identify its texels.
class TerrainAlbedo {
public:
  // Squared world units: a 10-by-10 patch rejects tiny isolated triangles.
  // Partition cell dimensions are mission data, so this is a fixed area floor.
  static constexpr double minimum_area = 100.;

  void add_triangle(int texture, std::uint64_t version,
                    const std::array<float, 3> &first,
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
    projected_areas_[{texture, version}] += projected_area;
    total_area_ += projected_area;
  }

  void discard_sample() {
    if (!frozen_) {
      projected_areas_.clear();
      total_area_ = 0.;
    }
  }

  template <class TextureLookup> bool freeze(TextureLookup lookup_texture) {
    if (frozen_)
      return false;
    if (total_area_ <= minimum_area) {
      discard_sample();
      return false;
    }
    std::array<double, 3> weighted_colour{};
    double measured_area = 0.;
    std::size_t measured_textures = 0;
    for (const auto &[sample, projected_area] : projected_areas_) {
      const auto &[handle, version] = sample;
      const auto &texture = lookup_texture(handle);
      const auto &texels = texture.pixels;
      if (texture.version != version || texels.empty())
        continue;
      ++measured_textures;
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
    if (measured_area <= minimum_area) {
      discard_sample();
      return false;
    }
    for (unsigned channel = 0; channel < 3; ++channel)
      albedo_[channel] = float(weighted_colour[channel] / measured_area);
    frozen_ = true;
    total_area_ = measured_area;
    measured_textures_ = measured_textures;
    projected_areas_.clear();
    return true;
  }

  bool frozen() const { return frozen_; }
  const std::array<float, 3> &albedo() const { return albedo_; }
  double area() const { return total_area_; }
  std::size_t texture_count() const {
    return frozen_ ? measured_textures_ : projected_areas_.size();
  }

private:
  std::map<std::pair<int, std::uint64_t>, double> projected_areas_;
  double total_area_{};
  std::size_t measured_textures_{};
  std::array<float, 3> albedo_{};
  bool frozen_{};
};

} // namespace mw34::sun
