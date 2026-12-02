#pragma once
#include "campaign_sun_flare.hpp"
#include "gamez/zclass/cls_data.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_draw.h"
#include <cmath>
#include <cstring>
#include <unordered_set>
#include <vector>

namespace mw34::campaign {

// Borrowed native pointers belong to the mission, never to render packets.
// Retirement must clear them before classes or models release their storage.
class SunFlareBinding {
public:
  void clear() noexcept {
    world_ = nullptr;
    record_ = nullptr;
    distance_ = 0.f;
    state_ = {};
    inserting_ = false;
  }

  void refresh(zcls::Node* root, bool lighting_on, bool profile_resolved,
               SkySource sky_source, const sun::Settings& final_sun) {
    clear();
    if (!root) return;
    constexpr std::size_t traversal_limit = 65536;
    constexpr unsigned depth_limit = 512;
    std::unordered_set<zcls::Node*> visited, ancestors;
    zcls::Node* authored = nullptr;
    unsigned matches = 0;
    std::size_t remaining_links = traversal_limit;
    // Validate before node_find: its original recursive walk has no cycle or
    // depth guard. Shared descendants count once; a cycle is an unsafe binding.
    const auto walk = [&](auto&& self, zcls::Node* node, unsigned depth) -> bool {
      if (!node || depth > depth_limit || ancestors.count(node)) return false;
      if (visited.count(node)) return true;
      if (visited.size() >= traversal_limit) return false;
      visited.insert(node);
      ancestors.insert(node);
      if (std::strcmp(node->name(), "sunpoly") == 0) {
        authored = node;
        ++matches;
      }
      const int32_t count = node->child_count();
      if (count < 0 || static_cast<std::size_t>(count) > remaining_links ||
          (count && !node->children)) return false;
      remaining_links -= count;
      for (int32_t i = 0; i < count; ++i)
        if (!self(self, node->children[i], depth + 1)) return false;
      ancestors.erase(node);
      return true;
    };
    if (!walk(walk, root, 0) || matches != 1) return;
    if (zcls::node_find(root, "sunpoly") != authored) return;

    visited.clear();
    std::vector<zcls::Node*> pending{authored};
    bool beneath_horizon = false;
    remaining_links = traversal_limit;
    while (!pending.empty()) {
      zcls::Node* node = pending.back();
      pending.pop_back();
      if (!node) return;
      if (!visited.insert(node).second) continue;
      if (visited.size() > traversal_limit) return;
      if (node != authored && std::strcmp(node->name(), "horizon") == 0)
        beneath_horizon = true;
      const int32_t count = node->parent_count();
      if (count < 0 || static_cast<std::size_t>(count) > remaining_links ||
          (count && !node->parents)) return;
      remaining_links -= count;
      for (int32_t i = 0; i < count; ++i) pending.push_back(node->parents[i]);
    }
    if (!beneath_horizon || !authored->model) return;
    auto& model = *authored->model;
    const uint32_t light_count = model.count(0x20);
    if (!model.lights || light_count > traversal_limit) return;
    zmod::Light* record = nullptr;
    for (uint32_t i = 0; i < light_count; ++i) {
      int32_t enabled;
      std::memcpy(&enabled, model.lights[i].raw + 0x3c, sizeof enabled);
      if (!enabled) continue;
      if (record) return;
      record = &model.lights[i];
    }
    if (!record || !record->vertices) return;
    int32_t vertex_count;
    std::memcpy(&vertex_count, record->raw + 0x0c, sizeof vertex_count);
    if (vertex_count != 1) return;
    const float x = record->vertices[0], y = record->vertices[1], z = record->vertices[2];
    const float distance = std::sqrt(x * x + y * y + z * z);
    if (!std::isfinite(distance) || distance <= 0.f) return;
    // Keep no borrowed pointer unless the flare is governed: an ungoverned
    // binding then holds nothing that could outlive the mission's models.
    const zrndr::SunFlareState state =
        resolve_sun_flare(lighting_on, profile_resolved, true, sky_source, final_sun);
    if (!state.governed) return;
    world_ = root;
    record_ = record;
    distance_ = distance;
    state_ = state;
  }

  bool keep(const uint8_t* light) const noexcept {
    return !state_.governed || !record_ || light != record_->raw + 0x30 || inserting_;
  }

  void append(zcls::Camera* camera, int32_t from) {
    if (!state_.governed || !state_.draw || !record_ || !camera ||
        camera->nodes[0] != world_ || from < 0 || from > zrndr::flare_count()) return;
    float point[3];
    for (int i = 0; i < 3; ++i)
      point[i] = camera->get<float>(0x2c + 4 * i) + state_.direction[i] * distance_;
    struct InsertionScope {
      bool& inserting;
      bool saved;
      explicit InsertionScope(bool& flag) : inserting(flag), saved(flag) { inserting = true; }
      ~InsertionScope() { inserting = saved; }
    } insertion(inserting_);
    zmod::flare_add_world(point, record_->color, *record_);
  }

private:
  zcls::Node* world_{};
  zmod::Light* record_{};
  float distance_{};
  zrndr::SunFlareState state_{};
  bool inserting_{};
};

// Frontend instances and flare callbacks share the game thread. Resolve the
// active renderer in the trampolines rather than retaining an instance here.
inline unsigned& sun_flare_live_instances() {
  static unsigned count = 0;
  return count;
}
inline void retain_sun_flare_hooks(bool (*keep)(const uint8_t*),
                                   void (*append)(zcls::Camera*, int32_t)) {
  if (sun_flare_live_instances()++ == 0) {
    zrndr::flare_hooks().keep = keep;
    zrndr::flare_hooks().before_pick = append;
  }
}
inline void release_sun_flare_hooks(bool (*keep)(const uint8_t*),
                                    void (*append)(zcls::Camera*, int32_t)) {
  if (--sun_flare_live_instances() == 0) {
    if (zrndr::flare_hooks().keep == keep) zrndr::flare_hooks().keep = nullptr;
    if (zrndr::flare_hooks().before_pick == append) zrndr::flare_hooks().before_pick = nullptr;
  }
}

} // namespace mw34::campaign
