#pragma once

#include <cstdint>

namespace mech3::shot_presentation {

using NodeId = std::uint64_t;
using OpaqueHandle = std::uintptr_t;

// Synchronous read-only firing context copied by value on the game thread.
struct FireContext {
  const char* weapon_key = nullptr;
  const char* weapon_name = nullptr;
  const char* firepoint_name = nullptr;
  std::int32_t firepoint_part = -1;
  std::int32_t firepoint_model_part = -1;
  float firepoint_offset[3] = {0.0f, 0.0f, 0.0f};
  const void* mount_node = nullptr;
  const void* owner_node = nullptr;
  float native_muzzle[3] = {0.0f, 0.0f, 0.0f};
  float direction[3] = {0.0f, 0.0f, 0.0f};
  bool has_attached_fire = false;
};

struct AttachedAnimEvent {
  OpaqueHandle anim_instance = 0;
  const char* anim_name = nullptr;
  const void* attach_node = nullptr;
  float attach_offset[3] = {0.0f, 0.0f, 0.0f};
};

struct ProjectileSpawnEvent {
  OpaqueHandle projectile = 0;
  const void* projectile_node = nullptr;
  const void* owner_node = nullptr;
  const char* weapon_key = nullptr;
  OpaqueHandle fire_anim_instance = 0;
  const void* attach_node = nullptr;
  float native_start[3] = {0.0f, 0.0f, 0.0f};
  float direction[3] = {0.0f, 0.0f, 0.0f};
  bool is_instant = false;
};

struct ProjectileCommitEvent {
  OpaqueHandle projectile = 0;
  const void* projectile_node = nullptr;
  float segment_start[3] = {0.0f, 0.0f, 0.0f};
  float segment_end[3] = {0.0f, 0.0f, 0.0f};
};

struct ProjectileRetireEvent {
  OpaqueHandle projectile = 0;
  const void* projectile_node = nullptr;
};

struct AnimTranslateEvent {
  OpaqueHandle anim_instance = 0;
  std::int16_t ref_id = 0;
  const void* attach_node = nullptr;
  NodeId attach_node_life = 0;
  const void* target_node = nullptr;
  NodeId target_node_life = 0;
  const char* target_node_name = nullptr;
  float event_offset[3] = {0.0f, 0.0f, 0.0f};
  float native_translation[3] = {0.0f, 0.0f, 0.0f};
};

// Optional game-thread presentation observer installed by a frontend.
// Heads without an observer leave the slot null and keep native behavior unchanged.
class Observer {
 public:
  virtual ~Observer() = default;
  virtual void on_fire_begin(const FireContext&) noexcept {}
  virtual void on_fire_end() noexcept {}
  virtual void on_attached_anim(const AttachedAnimEvent&) noexcept {}
  virtual void on_projectile_spawn(const ProjectileSpawnEvent&) noexcept {}
  virtual void on_projectile_commit(const ProjectileCommitEvent&) noexcept {}
  virtual void on_projectile_retire(const ProjectileRetireEvent&) noexcept {}
  virtual void on_anim_translate(const AnimTranslateEvent&) noexcept {}
  virtual void on_reset() noexcept {}
  virtual bool resolve_render_offset(const void* node, NodeId node_life,
                                     float out_world_offset[3]) noexcept {
    (void)node;
    (void)node_life;
    (void)out_world_offset;
    return false;
  }
};

inline Observer*& observer_slot() noexcept {
  static Observer* slot = nullptr;
  return slot;
}

inline bool has_observer() noexcept { return observer_slot() != nullptr; }

inline Observer* active_observer() noexcept { return observer_slot(); }

inline Observer* set_observer(Observer* observer) noexcept {
  Observer*& slot = observer_slot();
  Observer* previous = slot;
  slot = observer;
  return previous;
}

class ScopedObserver {
 public:
  explicit ScopedObserver(Observer* observer) noexcept
      : installed_(observer), previous_(set_observer(observer)) {}
  ~ScopedObserver() noexcept {
    if (observer_slot() == installed_) observer_slot() = previous_;
  }
  ScopedObserver(const ScopedObserver&) = delete;
  ScopedObserver& operator=(const ScopedObserver&) = delete;

 private:
  Observer* installed_ = nullptr;
  Observer* previous_ = nullptr;
};

class ScopedFire {
 public:
  explicit ScopedFire(const FireContext& context) noexcept {
    if (Observer* observer = observer_slot()) {
      observer_ = observer;
      observer->on_fire_begin(context);
    }
  }
  ~ScopedFire() noexcept {
    if (observer_ && observer_slot() == observer_) observer_->on_fire_end();
  }
  ScopedFire(const ScopedFire&) = delete;
  ScopedFire& operator=(const ScopedFire&) = delete;

 private:
  Observer* observer_ = nullptr;
};

inline void observe_attached_anim(const AttachedAnimEvent& event) noexcept {
  if (Observer* observer = observer_slot()) observer->on_attached_anim(event);
}

inline void observe_projectile_spawn(const ProjectileSpawnEvent& event) noexcept {
  if (Observer* observer = observer_slot()) observer->on_projectile_spawn(event);
}

inline void observe_projectile_commit(const ProjectileCommitEvent& event) noexcept {
  if (Observer* observer = observer_slot()) observer->on_projectile_commit(event);
}

inline void observe_projectile_retire(const ProjectileRetireEvent& event) noexcept {
  if (Observer* observer = observer_slot()) observer->on_projectile_retire(event);
}

inline void observe_anim_translate(const AnimTranslateEvent& event) noexcept {
  if (Observer* observer = observer_slot()) observer->on_anim_translate(event);
}

inline void observe_reset() noexcept {
  if (Observer* observer = observer_slot()) observer->on_reset();
}

inline bool resolve_render_offset(const void* node, NodeId node_life,
                                  float out_world_offset[3]) noexcept {
  if (Observer* observer = observer_slot())
    return observer->resolve_render_offset(node, node_life, out_world_offset);
  return false;
}

}  // namespace mech3::shot_presentation
