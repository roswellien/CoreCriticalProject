#pragma once

#include "gamez/zweapon/zweapon.h"
#include "mech3/shot_presentation.h"

namespace zwep {

inline void observe_projectile_spawn(const WeaponDef* def, const Projectile* p, Handle fire_anim,
                                     Handle attach_node) noexcept {
  if (!mech3::shot_presentation::has_observer()) return;
  mech3::shot_presentation::ProjectileSpawnEvent ev{};
  ev.projectile = reinterpret_cast<mech3::shot_presentation::OpaqueHandle>(p);
  ev.projectile_node = p->node;
  ev.owner_node = p->owner;
  ev.weapon_key = def->key;
  ev.fire_anim_instance = reinterpret_cast<mech3::shot_presentation::OpaqueHandle>(fire_anim);
  ev.attach_node = attach_node;
  ev.native_start[0] = p->position.x;
  ev.native_start[1] = p->position.y;
  ev.native_start[2] = p->position.z;
  ev.direction[0] = p->direction.x;
  ev.direction[1] = p->direction.y;
  ev.direction[2] = p->direction.z;
  ev.is_instant = (def->flags & kInstant) != 0;
  mech3::shot_presentation::observe_projectile_spawn(ev);
}

inline void observe_projectile_commit(const Projectile* p) noexcept {
  if (!mech3::shot_presentation::has_observer()) return;
  mech3::shot_presentation::ProjectileCommitEvent ev{};
  ev.projectile = reinterpret_cast<mech3::shot_presentation::OpaqueHandle>(p);
  ev.projectile_node = p->node;
  ev.segment_start[0] = p->position.x;
  ev.segment_start[1] = p->position.y;
  ev.segment_start[2] = p->position.z;
  ev.segment_end[0] = p->next_position.x;
  ev.segment_end[1] = p->next_position.y;
  ev.segment_end[2] = p->next_position.z;
  mech3::shot_presentation::observe_projectile_commit(ev);
}

inline void observe_projectile_retire(const Projectile* p) noexcept {
  if (!mech3::shot_presentation::has_observer()) return;
  mech3::shot_presentation::ProjectileRetireEvent ev{};
  ev.projectile = reinterpret_cast<mech3::shot_presentation::OpaqueHandle>(p);
  ev.projectile_node = p->node;
  mech3::shot_presentation::observe_projectile_retire(ev);
}

}  // namespace zwep
