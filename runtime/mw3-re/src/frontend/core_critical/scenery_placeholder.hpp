#pragma once

#include "gamez/zclass/cls_zbd.h"
#include "gamez/zmodel/gmod_const.h"
#include "prepared_models.hpp"
#include "renderer/donor_retarget.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace cc_mw3_re::scenery_placeholder {

constexpr std::string_view member = "zbd/c1/gamez.zbd";
constexpr std::string_view sha256 =
    "552fd635bb6ee506c4d0aa85299bb672c3e4aa79e1cdb3f0b0a0d7f6f98fd64f";
constexpr std::uint64_t bytes = 11412064;
constexpr std::array<std::uint32_t, 7> slot_bases{605, 678, 747, 784, 820, 912, 1039};
constexpr unsigned slots_per_set = 12;
constexpr unsigned shadow = 1;
constexpr unsigned far_mesh = 2;
constexpr unsigned stump = 3;
constexpr std::size_t replacement_count = slot_bases.size() * (slots_per_set - 1);

inline zcls::ZbdSourceRequest source_request() {
  zcls::ZbdSourceRequest request{std::string(member), std::string(sha256), bytes, {}};
  for (const auto base : slot_bases)
    for (unsigned part = 0; part < slots_per_set; ++part)
      if (part != shadow)
        request.model_slots.insert(base + part);
  return request;
}

inline int part_for(std::uint32_t slot) {
  for (const auto base : slot_bases)
    if (slot >= base && slot < base + slots_per_set && slot != base + shadow)
      return static_cast<int>(slot - base);
  return -1;
}

inline bool pinned(const zcls::WorldSourceIdentity &source, std::uint64_t epoch) {
  return epoch != 0 && source.load_epoch == epoch && source.kind == "gamez-zbd-v27" &&
         source.member == member && source.sha256 == sha256 && source.bytes == bytes;
}

inline int bound_part(const zcls::Node *node) {
  if (!node || !node->model || !node->source_asset || !node->source_asset->world ||
      node->source_asset != node->model->world_source_asset)
    return -1;
  const auto &source = *node->source_asset->world;
  const int part = part_for(source.model_slot);
  if (part < 0 || !pinned(source, zcls::world_source_epoch()) ||
      node->model != zmod::model_at(static_cast<std::int32_t>(source.model_slot)))
    return -1;
  return part;
}

inline ::platform::prepared::Matrix matrix(const float *m) {
  return {m[0], m[3], m[6], m[9], m[1], m[4], m[7], m[10],
          m[2], m[5], m[8], m[11], 0, 0, 0, 1};
}

inline ::platform::prepared::Batch box(float half_width, float low, float high,
                                      float half_depth, std::uint32_t color) {
  using Point = std::array<float, 3>;
  const std::array<Point, 8> corners{{
      {-half_width, low, -half_depth}, {half_width, low, -half_depth},
      {half_width, high, -half_depth}, {-half_width, high, -half_depth},
      {-half_width, low, half_depth}, {half_width, low, half_depth},
      {half_width, high, half_depth}, {-half_width, high, half_depth},
  }};
  const std::array<std::array<unsigned, 4>, 6> faces{{
      {0, 3, 2, 1}, {4, 5, 6, 7}, {0, 4, 7, 3},
      {1, 2, 6, 5}, {0, 1, 5, 4}, {3, 7, 6, 2},
  }};
  constexpr std::array<Point, 6> normals{{
      {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0},
  }};
  constexpr std::array<unsigned, 6> indices{0, 1, 2, 0, 2, 3};
  ::platform::prepared::Batch batch;
  batch.color = color;
  batch.vertices.reserve(faces.size() * indices.size());
  for (std::size_t face = 0; face < faces.size(); ++face)
    for (const auto index : indices) {
      const auto &point = corners[faces[face][index]];
      const auto &normal = normals[face];
      batch.vertices.push_back(
          {point[0], point[1], point[2], normal[0], normal[1], normal[2], 0.5f, 0.5f});
    }
  return batch;
}

inline PreparedBatchDraw draw(unsigned part, const ::platform::ModelDrawContext &context) {
  // Stylized markers make an incorrect LOD or destruction transition easy to spot.
  static const auto near_batch = box(1.05f, 0.f, 10.5f, 0.85f, 0xffff862b);
  static const auto far_batch = box(1.05f, 0.f, 10.5f, 0.85f, 0xfffcb54a);
  static const auto stump_batch = box(1.05f, 0.f, 1.1f, 0.85f, 0xffb76938);
  static const auto debris_batch = box(0.35f, -0.65f, 0.65f, 0.35f, 0xffe2ac67);
  static const ::platform::prepared::Image white{"scenery-placeholder", 1, 1, 0, {0xffff}};

  PreparedBatchDraw result;
  const std::array<const ::platform::prepared::Batch *, 4> fixed_parts{
      &near_batch, nullptr, &far_batch, &stump_batch};
  result.batch = part < fixed_parts.size() ? fixed_parts[part] : &debris_batch;
  result.texture = &white;
  result.world = matrix(context.model_to_world);
  result.camera = matrix(context.model_to_camera);
  if (part == far_mesh && context.world_to_camera) {
    // The stock facade already selected the far LOD. Draw a solid marker
    // using the original world pivot and the same camera as the near mesh.
    result.camera = mw34::donor::product(matrix(context.world_to_camera), result.world);
  }
  return result;
}

} // namespace cc_mw3_re::scenery_placeholder
