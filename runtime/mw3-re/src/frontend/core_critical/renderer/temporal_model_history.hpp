#pragma once

#include "prepared_skinning.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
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
};

// Mixes only the fields that tell one frame's objects apart. Keys that differ in another field
// share a bucket, and operator== still keeps them separate.
struct ModelObjectKeyHash {
  std::size_t operator()(const ModelObjectKey &key) const noexcept {
    const std::uint64_t fields[]{key.node,      key.node_life, key.geometry_key,
                                 key.model_ptr, key.skin_key,  key.node_serial,
                                 (std::uint64_t(key.sub_index) << 8) | (key.kind << 2) |
                                     (key.view_role << 1) | std::uint64_t(key.camera_space)};
    std::uint64_t hash = 0;
    for (const std::uint64_t field : fields) {
      hash = (hash ^ field) * 0x9E3779B97F4A7C15ULL; // 2^64 / golden ratio
      hash ^= hash >> 32;
    }
    return std::size_t(hash);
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

// The number an object has on the GPU during one frame. `frame_numbering` names the frame's
// numbering, so that a number left over from an earlier frame is recognised as stale.
struct ModelObjectNumber {
  std::uint64_t frame_numbering{};
  std::uint32_t id{};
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

    auto &entry = ensure_storage()[key];
    auto &pending_entry = entry.pending;
    if (!entry.has_pending) {
      entry.has_pending = true;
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

    if (!entry.has_completed)
      return report(ModelLookupStatus::missing_key);
    const auto &prev = entry.completed;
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
    auto &entry = ensure_storage()[key];
    entry.has_pending = true;
    entry.pending.ambiguous = true;
  }

  // Where the renderer keeps this frame's GPU number of an object it has observed, or null.
  // Valid until the next commit() or clear().
  ModelObjectNumber *object_number(const ModelObjectKey &key) noexcept {
    if (!storage_)
      return nullptr;
    const auto it = storage_->find(key);
    return it == storage_->end() ? nullptr : &it->second.number;
  }

  const ModelObjectKey *unique_previous_key_for_diagnostics(
      const ModelObjectKey &key) const noexcept {
    // Diagnostic: candidates never authorize rendering.
    if (!storage_)
      return nullptr;
    const ModelObjectKey *match = nullptr;
    for (const auto &[candidate, entry] : *storage_) {
      if (!entry.has_completed || candidate.view_role != key.view_role ||
          candidate.camera_space != key.camera_space ||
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
    const auto it = storage_->find(key);
    return it != storage_->end() && it->second.has_pending && !it->second.pending.ambiguous;
  }

  // Commits pending poses from `completed_frame` for each view role where
  // `view_has_current[role]` is true. Absent views and absent models are
  // dropped so despawned or closed-zoom models never retain stale poses.
  void commit(std::uint64_t completed_frame,
              const std::array<bool, 2> &view_has_current) noexcept {
    if (!storage_)
      return;
    // Swap poses inside the existing entries: completion follows camera-history commit and
    // must not introduce an allocation failure after its transactional scope. An object seen
    // every frame also keeps its entry and, once both are large enough, its bone storage.
    auto &storage = *storage_;
    for (auto it = storage.begin(); it != storage.end();) {
      const auto &key = it->first;
      auto &entry = it->second;
      const bool keeps_pose = completed_frame != 0u && entry.has_pending &&
                              !entry.pending.ambiguous && key.view_role < 2u &&
                              view_has_current[key.view_role];
      if (!keeps_pose) {
        it = storage.erase(it);
        continue;
      }
      std::swap(entry.completed, entry.pending);
      entry.completed.frame = completed_frame;
      entry.has_completed = true;
      entry.has_pending = false;
      ++it;
    }
  }

  void clear() noexcept {
    storage_.reset();
  }

  std::size_t completed_count() const noexcept {
    return count_entries(&Entry::has_completed);
  }
  std::size_t pending_count() const noexcept {
    return count_entries(&Entry::has_pending);
  }

private:
  struct Entry {
    ModelPoseSnapshot completed, pending;
    bool has_completed{}, has_pending{};
    ModelObjectNumber number;
  };
  // Both frames' poses share one entry, so recording a pose also finds the previous one.
  // References to entries stay valid while others are added.
  using Storage = std::unordered_map<ModelObjectKey, Entry, ModelObjectKeyHash>;
  // MSVC's empty container allocates a sentinel. Keep even empty histories
  // allocation-free until an enabled temporal draw supplies a usable pose.
  std::unique_ptr<Storage> storage_;

  std::size_t count_entries(bool Entry::*flag) const noexcept {
    std::size_t count = 0;
    if (storage_)
      for (const auto &item : *storage_)
        count += item.second.*flag;
    return count;
  }

  Storage &ensure_storage() {
    if (!storage_)
      storage_ = std::make_unique<Storage>();
    return *storage_;
  }
};

} // namespace mw34::temporal
