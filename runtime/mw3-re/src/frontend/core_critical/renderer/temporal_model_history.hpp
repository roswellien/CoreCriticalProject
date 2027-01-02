#pragma once

#include "prepared_skinning.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace mw34::temporal {

// Stable identity for a moving GPU model draw (FidelityFX P3a, #1199).
// Keyed by view role, producer kind, node identity, monotonic node life/serial,
// source revision, load epoch, geometry key/hash, model/batch pointer, sub-index,
// and prepared skin identity. Never keyed by draw order or raw pointer alone.
struct ModelObjectKey {
  std::uint32_t view_role{};   // 0 = MainWorld, 1 = WorldZoom
  // The recorded pose is model-to-camera, not model-to-world. The cockpit sits so close to the eye
  // that world coordinates would round its motion by a visible part of a pixel.
  bool camera_space{};
  std::uint32_t kind{};        // 1 = native GPU, 2 = prepared GPU, 3 = prepared cockpit
  std::uintptr_t node{};
  std::uint64_t node_life{};
  std::uint32_t node_serial{};
  std::uint64_t source_revision{};
  std::uint64_t load_epoch{};
  std::uint64_t geometry_key{};
  std::uint64_t geometry_hash{};
  std::uintptr_t model_ptr{};
  std::uint32_t sub_index{};
  std::uint64_t skin_key{};

  bool has_lifetime_proof() const noexcept {
    return kind != 0u && geometry_key != 0u && (node_life != 0u || node_serial != 0u);
  }

  bool operator==(const ModelObjectKey &other) const noexcept {
    return view_role == other.view_role && camera_space == other.camera_space &&
           kind == other.kind && node == other.node &&
           node_life == other.node_life && node_serial == other.node_serial &&
           source_revision == other.source_revision && load_epoch == other.load_epoch &&
           geometry_key == other.geometry_key && geometry_hash == other.geometry_hash &&
           model_ptr == other.model_ptr && sub_index == other.sub_index &&
           skin_key == other.skin_key;
  }

  bool operator<(const ModelObjectKey &other) const noexcept {
    if (view_role != other.view_role) return view_role < other.view_role;
    if (camera_space != other.camera_space) return camera_space < other.camera_space;
    if (kind != other.kind) return kind < other.kind;
    if (node != other.node) return node < other.node;
    if (node_life != other.node_life) return node_life < other.node_life;
    if (node_serial != other.node_serial) return node_serial < other.node_serial;
    if (source_revision != other.source_revision) return source_revision < other.source_revision;
    if (load_epoch != other.load_epoch) return load_epoch < other.load_epoch;
    if (geometry_key != other.geometry_key) return geometry_key < other.geometry_key;
    if (geometry_hash != other.geometry_hash) return geometry_hash < other.geometry_hash;
    if (model_ptr != other.model_ptr) return model_ptr < other.model_ptr;
    if (sub_index != other.sub_index) return sub_index < other.sub_index;
    return skin_key < other.skin_key;
  }
};

struct ModelPoseSnapshot {
  std::uint64_t frame{};
  std::array<float, 12> world{}; // 3x4 rows: ModelInstance::sun_world, or camera if camera_space
  std::vector<mw34::skinning::Bone> bones;
  bool ambiguous{};
};

inline bool finite_world_rows(const std::array<float, 12> &world) noexcept {
  for (float value : world)
    if (!std::isfinite(value))
      return false;
  return true;
}

inline bool finite_bones(std::span<const mw34::skinning::Bone> bones) noexcept {
  for (const auto &bone : bones) {
    for (float value : bone.world)
      if (!std::isfinite(value))
        return false;
  }
  return true;
}

inline bool same_bones(const std::vector<mw34::skinning::Bone> &lhs,
                       std::span<const mw34::skinning::Bone> rhs) noexcept {
  if (lhs.size() != rhs.size())
    return false;
  if (lhs.empty())
    return true;
  return std::memcmp(lhs.data(), rhs.data(), lhs.size() * sizeof(mw34::skinning::Bone)) == 0;
}

enum class ModelLookupStatus : std::uint8_t {
  matched = 0,
  no_lifetime,
  nonfinite_pose,
  ambiguous_current,
  no_prev_frame,
  missing_key,
  ambiguous_prev,
  frame_mismatch,
  bone_count_mismatch,
};

// Per-drawn-frame history of moving GPU model poses (model-to-world + optional
// skinning bone palette), owned by the Vulkan backend and committed atomically
// with camera history completion.
class ModelHistory {
public:
  // Records this frame's pose for `key` into pending_ and returns the previous
  // completed drawn frame's pose if and only if it is consecutive, unambiguous,
  // finite, and has a matching bone count.
  const ModelPoseSnapshot *observe_and_lookup(const ModelObjectKey &key,
                                              const std::array<float, 12> &curr_world,
                                              std::span<const mw34::skinning::Bone> curr_bones,
                                              std::uint64_t expected_prev_frame,
                                              ModelLookupStatus *status = nullptr) {
    auto report = [&](ModelLookupStatus value) noexcept {
      if (status)
        *status = value;
      return nullptr;
    };
    if (!key.has_lifetime_proof())
      return report(ModelLookupStatus::no_lifetime);
    if (!finite_world_rows(curr_world) || !finite_bones(curr_bones)) {
      reject_pending(key);
      return report(ModelLookupStatus::nonfinite_pose);
    }

    auto &storage = ensure_storage();
    auto [it, inserted] = storage.pending.emplace(key, ModelPoseSnapshot{});
    auto &pending_entry = it->second;
    if (inserted) {
      pending_entry.world = curr_world;
      pending_entry.bones.assign(curr_bones.begin(), curr_bones.end());
      pending_entry.ambiguous = false;
    } else if (!pending_entry.ambiguous) {
      if (pending_entry.world != curr_world || !same_bones(pending_entry.bones, curr_bones))
        pending_entry.ambiguous = true;
    }

    if (pending_entry.ambiguous)
      return report(ModelLookupStatus::ambiguous_current);
    if (expected_prev_frame == 0u)
      return report(ModelLookupStatus::no_prev_frame);

    const auto prev_it = storage.completed.find(key);
    if (prev_it == storage.completed.end())
      return report(ModelLookupStatus::missing_key);
    const auto &prev = prev_it->second;
    if (prev.ambiguous)
      return report(ModelLookupStatus::ambiguous_prev);
    if (prev.frame != expected_prev_frame)
      return report(ModelLookupStatus::frame_mismatch);
    if (prev.bones.size() != curr_bones.size())
      return report(ModelLookupStatus::bone_count_mismatch);
    if (status)
      *status = ModelLookupStatus::matched;
    return &prev;
  }

  void reject_pending(const ModelObjectKey &key) {
    ensure_storage().pending[key].ambiguous = true;
  }

  const ModelObjectKey *unique_previous_key_for_diagnostics(
      const ModelObjectKey &key) const noexcept {
    // Diagnostic: candidates never authorize rendering.
    if (!storage_)
      return nullptr;
    const ModelObjectKey *match = nullptr;
    for (const auto &[candidate, pose] : storage_->completed) {
      if (candidate.view_role != key.view_role || candidate.camera_space != key.camera_space ||
          candidate.kind != key.kind ||
          candidate.geometry_key != key.geometry_key ||
          candidate.model_ptr != key.model_ptr ||
          candidate.sub_index != key.sub_index) {
        continue;
      }
      if (match != nullptr)
        return nullptr;
      match = &candidate;
    }
    return match;
  }

  // Readonly query of the current drawn frame's pending state (never mutates
  // history or invents a pose). Returns true iff `key` was observed in this
  // drawn frame and has not been marked ambiguous.
  bool pending_unambiguous(const ModelObjectKey &key) const noexcept {
    if (!storage_)
      return false;
    const auto it = storage_->pending.find(key);
    return it != storage_->pending.end() && !it->second.ambiguous;
  }

  // Commits pending poses from `completed_frame` for each view role where
  // `view_has_current[role]` is true. Absent views and absent models are
  // dropped so despawned or closed-zoom models never retain stale poses.
  void commit(std::uint64_t completed_frame,
              const std::array<bool, 2> &view_has_current) noexcept {
    if (!storage_)
      return;
    // Reuse pending map nodes: completion follows camera-history commit and
    // must not introduce an allocation failure after its transactional scope.
    auto &storage = *storage_;
    for (auto it = storage.pending.begin(); it != storage.pending.end();) {
      const auto &key = it->first;
      auto &entry = it->second;
      if (completed_frame == 0u || entry.ambiguous || key.view_role >= 2u ||
          !view_has_current[key.view_role]) {
        it = storage.pending.erase(it);
      } else {
        entry.frame = completed_frame;
        ++it;
      }
    }
    storage.completed.swap(storage.pending);
    storage.pending.clear();
  }

  void clear() noexcept {
    storage_.reset();
  }

  std::size_t completed_count() const noexcept {
    return storage_ ? storage_->completed.size() : 0;
  }
  std::size_t pending_count() const noexcept {
    return storage_ ? storage_->pending.size() : 0;
  }

private:
  struct Storage {
    std::map<ModelObjectKey, ModelPoseSnapshot> completed;
    std::map<ModelObjectKey, ModelPoseSnapshot> pending;
  };
  // MSVC's empty std::map allocates a sentinel. Keep even empty histories
  // allocation-free until an enabled temporal draw supplies a usable pose.
  std::unique_ptr<Storage> storage_;

  Storage &ensure_storage() {
    if (!storage_)
      storage_ = std::make_unique<Storage>();
    return *storage_;
  }
};

} // namespace mw34::temporal
