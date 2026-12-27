#include "physics_shots.h"

#include <algorithm>
#include <cmath>

#include "crt/msvc_rand.h"
#include "gamez/zutil/zfix.h"
#include "mech3/weapon.h"
#include "physics_flight.h"

namespace physics_shots {
namespace {

using physics_scheduler::Phase;
using physics_scheduler::WorkKey;

// A shootable missile's own size for the shots around it. The game's is its
// model's; larger here only costs other shots a wake.
constexpr float kShootableRadius = 5.0f;

bool is_drifting(const zwep::WeaponDef& def) { return def.flags & zwep::kRandomDeviation; }

// Constant velocity: the static world was cast at its spawn and it never turns.
bool is_straight(const zwep::Projectile& shot) { return shot.static_hits != 0; }

// These read the world in every sample of their flight, or are read in it:
//  - a shootable missile (LRM_BG) is itself in other shots' queries;
//  - a locked missile with Artemis FCS probes the ground and its line of sight;
//  - with the Artemis fix off, every locked missile reads the next shot's
//    settings (zwep::home), which may change at any time.
bool flies_every_sample(const zwep::WeaponDef& def, const zwep::Projectile& shot) {
  if (def.flags & zwep::kFlyoutHealth) return true;
  const bool is_locked = (def.flags & zwep::kLockOn) && shot.target_at;
  return is_locked && (shot.terrain_follow || !zfix::options().artemis);
}

// Whether a static hit's node moved after the cast, as zwep::collide asks it.
bool has_moved_since_cast(const zwep::Projectile& shot, const zwep::HitRecord& hit) {
  return hit.node && zwep::run_hooks().node_frame &&
         zwep::run_hooks().node_frame(hit.node) > static_cast<int32_t>(shot.static_frame);
}

// The distance one sample adds to `travelled`, as zwep::step works it out.
float straight_step_length(const zwep::Projectile& shot, float dt) {
  const zwep::Vec3f3 move{shot.velocity.x * dt, shot.velocity.y * dt, shot.velocity.z * dt};
  return std::sqrt((move.x * move.x + move.y * move.y) + move.z * move.z);
}

double distance(const zwep::Vec3f3& a, const zwep::Vec3f3& b) {
  const double x = static_cast<double>(a.x) - b.x;
  const double y = static_cast<double>(a.y) - b.y;
  const double z = static_cast<double>(a.z) - b.z;
  return std::sqrt(x * x + y * y + z * z);
}

void use_shot_zone(const zwep::Projectile& shot) {
  const bool has_no_zone = (shot.zone & 0xff) == 4;
  zwep::set_query_zone(has_no_zone ? zwep::run_state().tick_zone : shot.zone);
}

}  // namespace

ShotDriver::ShotDriver(physics_scheduler::Scheduler& scheduler, ClearSpace clear_space, Mode mode)
    : scheduler_(scheduler),
      clear_space_(std::move(clear_space)),
      mode_(mode),
      records_(zwep::state().pool.size()),
      dt_(zwep::hit_state().dt),
      random_state_(crt::msvc_rand_state()) {
  if (const auto added = scheduler_.add_dependency()) beam_dependency_ = *added;
}

void ShotDriver::stop(Halt reason) {
  if (halt_ == Halt::kNone) halt_ = reason;
}

bool ShotDriver::is_weapon_supported(const zwep::WeaponDef& def) {
  const uint32_t unsupported_flags =
      (def.flags & zwep::kBeam)
          ? zwep::kMultiTarget
          : zwep::kBounces | zwep::kInstant | zwep::kMine | zwep::kLockOnLead | zwep::kMultiTarget |
                zwep::kRemoteDetonate | zwep::kTetherGuided | zwep::kHitOwner;
  // A beam's detonation distance is its TAG hold time.
  const bool has_distance_fuse = !(def.flags & zwep::kBeam) && def.detonation_distance_sq != 0;
  const bool drifts_straight =
      is_drifting(def) && def.acceleration == 0 && !(def.flags & zwep::kLockOn);
  // zwep::update moves a shot without speed by the shot before it.
  const bool has_no_speed = !(def.flags & zwep::kBeam) && !(def.velocity > 0);
  const bool is_supported = !(def.flags & unsupported_flags) && def.gravity == 0 &&
                            !has_distance_fuse && !drifts_straight && !has_no_speed;
  if (is_supported) return true;
  if (!unsupported_weapon_) unsupported_weapon_ = &def;
  stop(Halt::kUnsupportedWeapon);
  return false;
}

ShotDriver::Record* ShotDriver::find(zwep::Projectile* shot) {
  const size_t slot = static_cast<size_t>(shot - zwep::state().pool.data());
  if (slot < records_.size() && records_[slot].in_flight) return &records_[slot];
  stop(Halt::kUnknownShot);
  return nullptr;
}

template <typename Visit>
void ShotDriver::for_each_shot(Visit visit) {
  for (zwep::WeaponDef& def : zwep::state().defs) {
    if (def.flags & zwep::kBeam) continue;
    for (zwep::Projectile* shot = def.active; shot; shot = shot->next)
      if (Record* record = find(shot)) visit(shot, *record);
  }
}

// --- Where a shot should be at this moment ---

uint64_t ShotDriver::last_due_update(const Record& record) const {
  if (stage_ == Stage::kBefore) return sample_ - 1;
  if (stage_ == Stage::kUpdating) return record.passed == sample_ ? sample_ : sample_ - 1;
  return sample_;
}

uint64_t ShotDriver::last_due_commit() const {
  return stage_ == Stage::kAfter ? sample_ : sample_ - 1;
}

// Works out the samples a shot has skipped, up to now. Nothing but the shot
// changes, except that drifting missiles draw their random numbers: those catch
// up together (catch_up_drifting), so that each draws in its turn.
void ShotDriver::catch_up(zwep::Projectile* shot, Record& record) {
  if (is_drifting(*record.def)) return catch_up_drifting();
  const uint64_t update_target = last_due_update(record);
  const uint64_t commit_target = last_due_commit();
  if (record.committed < record.updated && record.updated <= commit_target) commit(shot, record);
  if (is_straight(*shot) && commit_target > record.committed + 1)
    jump(shot, record, static_cast<uint32_t>(commit_target - record.committed - 1));
  while (halt_ == Halt::kNone && record.updated < update_target) {
    fly_unchecked(shot, record);
    if (record.updated <= commit_target) commit(shot, record);
  }
}

void ShotDriver::catch_up_drifting() {
  check_draws();
  uint64_t first = UINT64_MAX;
  uint64_t last = 0;
  for_each_shot([&](zwep::Projectile*, Record& record) {
    if (!is_drifting(*record.def)) return;
    first = std::min(first, record.updated + 1);
    last = std::max(last, last_due_update(record));
  });
  const uint64_t commit_target = last_due_commit();
  for (uint64_t sample = first; sample <= last && halt_ == Halt::kNone; ++sample)
    for_each_shot([&](zwep::Projectile* shot, Record& record) {
      const bool owes_this_sample =
          is_drifting(*record.def) && record.updated < sample && sample <= last_due_update(record);
      if (!owes_this_sample) return;
      fly_unchecked(shot, record);
      if (record.updated <= commit_target) commit(shot, record);
    });
  random_state_ = crt::msvc_rand_state();
}

// Skips `samples` updates and commits of a straight shot at once. The caller runs
// at least one more in full, which also puts the scene node in its place.
void ShotDriver::jump(zwep::Projectile* shot, Record& record, uint32_t samples) {
  const zwep::Vec3f3 move{shot->velocity.x * dt_, shot->velocity.y * dt_, shot->velocity.z * dt_};
  uint32_t* rounds = &counts_.jump_rounds;
  const zwep::Vec3f3 position{
      physics_flight::add_repeatedly(shot->position.x, move.x, samples, rounds),
      physics_flight::add_repeatedly(shot->position.y, move.y, samples, rounds),
      physics_flight::add_repeatedly(shot->position.z, move.z, samples, rounds)};
  const float travelled = physics_flight::add_repeatedly(
      shot->travelled, straight_step_length(*shot, dt_), samples, rounds);
  const float age = physics_flight::add_repeatedly(shot->age, dt_, samples, rounds);

  if (mode_ == Mode::kAudit) {
    for (uint32_t i = 0; i < samples; ++i) {
      fly_unchecked(shot, record);
      commit(shot, record);
    }
    const bool is_same = shot->position.x == position.x && shot->position.y == position.y &&
                         shot->position.z == position.z && shot->travelled == travelled &&
                         shot->age == age;
    if (!is_same) stop(Halt::kMissedEvent);
    return;
  }
  shot->position = shot->next_position = position;
  shot->travelled = travelled;
  shot->age = age;
  record.updated += samples;
  record.committed += samples;
}

// One skipped sample: zwep::update without the collision check, which the
// movement bound says would find nothing.
void ShotDriver::fly_unchecked(zwep::Projectile* shot, Record& record) {
  if (record.committed < record.updated) commit(shot, record);
  const uint32_t random_before = crt::msvc_rand_state();
  zwep::Vec3f3 move{};
  if ((record.def->flags & zwep::kLockOn) && shot->target_at) zwep::home(record.def, shot);
  zwep::step(record.def, shot, &move);
  shot->next_position = {shot->position.x + move.x, shot->position.y + move.y,
                         shot->position.z + move.z};
  ++record.updated;
  ++counts_.skipped_steps;
  const bool drew = crt::msvc_rand_state() != random_before;
  if (drew && !is_drifting(*record.def)) stop(Halt::kUnannouncedDraw);
  if (shot->state != 1) stop(Halt::kMissedEvent);  // it reached its range
  if (mode_ == Mode::kAudit) audit(shot, record);
}

void ShotDriver::commit(zwep::Projectile* shot, Record& record) {
  zwep::commit_one(record.def, shot);
  record.committed = record.updated;
}

// The skipped collision check, by the queries alone: zwep::collide would also
// play a splash and use up a static hit.
void ShotDriver::audit(zwep::Projectile* shot, const Record& record) {
  if (is_straight(*shot) && shot->static_next < shot->statics.count) {
    const zwep::HitRecord& next = shot->statics.rec[shot->static_next];
    const bool is_reached = !(shot->travelled * shot->travelled < next.distance_sq);
    if (is_reached || has_moved_since_cast(*shot, next)) stop(Halt::kMissedEvent);
  }
  const zwep::RunHooks& hooks = zwep::run_hooks();
  if (!hooks.segment) return;
  const uint32_t saved_zone = zwep::query_zone();
  if (stage_ != Stage::kUpdating) zwep::run_state().tick_zone = saved_zone;
  use_shot_zone(*shot);
  // A shot of the same shooter may be in the middle of its hit, with it hidden.
  const zwep::HitHooks& hit_hooks = zwep::hit_hooks();
  const bool was_hidden = hit_hooks.node_intersect && !hit_hooks.node_intersect(shot->owner);
  zwep::hide_shooter(record.def, shot);
  if (is_straight(*shot) && hooks.query_since) hooks.query_since(1, shot->static_frame);
  zwep::HitList found;
  if (hooks.segment(&shot->position, &shot->next_position, &found) == 0) stop(Halt::kMissedEvent);
  if (is_straight(*shot) && hooks.query_since) hooks.query_since(0, 0xffffffffu);
  zwep::show_shooter(record.def, shot);
  if (was_hidden && hit_hooks.set_intersect) hit_hooks.set_intersect(shot->owner, 0);
  zwep::set_query_zone(saved_zone);
}

// --- When a shot must next be looked at ---

uint32_t ShotDriver::samples_without_event(zwep::Projectile* shot, const Record& record,
                                           const zwep::Vec3f3& from) const {
  const zwep::WeaponDef& def = *record.def;
  if (shot->health == 0 || flies_every_sample(def, *shot)) return 0;
  uint32_t free_samples = physics_flight::kFarthestSample;
  if (is_straight(*shot)) {
    const float step_length = straight_step_length(*shot, dt_);
    const auto at_range = [&](float travelled) { return !(travelled < def.range); };
    free_samples =
        physics_flight::first_addition_reaching(shot->travelled, step_length, at_range) - 1;
    if (shot->static_next < shot->statics.count) {
      const zwep::HitRecord& next = shot->statics.rec[shot->static_next];
      if (has_moved_since_cast(*shot, next)) return 0;
      const auto at_hit = [&](float travelled) {
        return !(travelled * travelled < next.distance_sq);
      };
      free_samples = std::min(
          free_samples,
          physics_flight::first_addition_reaching(shot->travelled, step_length, at_hit) - 1);
    }
  } else {
    const double range_left = static_cast<double>(def.range) - shot->travelled;
    free_samples = physics_flight::samples_within(def, *shot, dt_, range_left);
  }
  const double space = clear_space_(def, *shot, from);
  return std::min(free_samples, physics_flight::samples_within(def, *shot, dt_, space));
}

// Needs the shot caught up.
void ShotDriver::set_wake(zwep::Projectile* shot, Record& record) {
  if (stage_ != Stage::kUpdating) zwep::run_state().tick_zone = zwep::query_zone();
  const bool is_between_update_and_commit = record.committed < record.updated;
  const zwep::Vec3f3 from = is_between_update_and_commit ? shot->next_position : shot->position;
  const uint32_t free_samples = samples_without_event(shot, record, from);
  record.wake = record.updated + free_samples + 1;
  record.room_centre = from;
  record.room = physics_flight::farthest_move(*record.def, *shot, dt_, free_samples);
  // Due in the tick now running: update_shots will reach it, and the scheduler
  // rightly refuses a visit that asks for itself.
  if (stage_ == Stage::kUpdating && record.wake == sample_) return;
  scheduler_.request(record.dependency, WorkKey{record.wake, Phase::kActionLists, kActionList});
}

// --- The tick ---

void ShotDriver::check_draws() {
  if (!may_draw_ && crt::msvc_rand_state() != random_state_) stop(Halt::kUnannouncedDraw);
  random_state_ = crt::msvc_rand_state();
}

void ShotDriver::arrive(const WorkKey& key) {
  check_draws();
  may_draw_ = false;
  if (zwep::hit_state().dt != dt_) stop(Halt::kStepChanged);
  sample_ = key.sample;
  const WorkKey weapons{key.sample, Phase::kActionLists, kActionList};
  stage_ = key < weapons ? Stage::kBefore : Stage::kAfter;
}

// zwep::tick, for the shots that are due.
void ShotDriver::visit(const WorkKey& key) {
  arrive(key);
  if (halt_ != Halt::kNone) return;
  ++counts_.visits;
  std::vector<zwep::WeaponDef>& defs = zwep::state().defs;
  zwep::run_state().tick_zone = zwep::query_zone();
  if (radar_sample_ != sample_) mech3::radar_clear();
  radar_sample_ = sample_;

  stage_ = Stage::kUpdating;
  bool is_beam_firing = false;
  for (updating_def_ = 0; updating_def_ < defs.size(); ++updating_def_) {
    zwep::WeaponDef& def = defs[updating_def_];
    if (!def.key) continue;
    if (!(def.flags & zwep::kBeam)) {
      update_shots(def, sample_);
    } else if (def.beams && is_weapon_supported(def)) {
      is_beam_firing = true;
      catch_up_drifting();
      may_draw_ = true;
      zwep::beam_update(&def);
      may_draw_ = false;
      random_state_ = crt::msvc_rand_state();
    }
    if (halt_ != Halt::kNone) return;
  }

  // The commits move shootable missiles, and the audit must see them where they were.
  if (mode_ == Mode::kAudit) read_all();
  stage_ = Stage::kCommitting;
  for (zwep::WeaponDef& def : defs)
    if (def.key && !(def.flags & zwep::kBeam)) commit_shots(def, sample_);
  zwep::set_query_zone(zwep::run_state().tick_zone);

  stage_ = Stage::kAfter;
  for (zwep::Projectile* shot : moved_shootable_) {
    // Its node trails it by a sample (commit_one), so both places count.
    const zwep::Vec3f3 at = shot->position;
    const float trail = shot->max_speed * dt_ * 2;
    space_changed(shot->node, at, kShootableRadius + trail);
  }
  moved_shootable_.clear();
  if (is_beam_firing) beams_changed();
}

void ShotDriver::update_shots(zwep::WeaponDef& def, uint64_t sample) {
  for (zwep::Projectile* shot = def.active; shot; shot = shot->next) {
    Record* record = find(shot);
    if (!record) return;
    if (shot->tick) shot->tick(shot);  // the radar's: puts the shot on its list
    if (record->wake > sample) {
      record->passed = sample;
      continue;
    }
    // Anything below may draw, so the drifting missiles go first.
    catch_up_drifting();
    catch_up(shot, *record);
    record->passed = record->updated = sample;
    updating_shot_ = shot;
    may_draw_ = true;
    update_shot(&def, shot);
    may_draw_ = false;
    random_state_ = crt::msvc_rand_state();
    updating_shot_ = nullptr;
    if (shot->state == 1) set_wake(shot, *record);
    if (halt_ != Halt::kNone) return;
  }
}

// One shot's part of zwep::update, whose own loop cannot leave shots out. Mines
// and INSTANT weapons never get here (is_weapon_supported). The paired tests
// would show a difference if zwep::update changed.
void ShotDriver::update_shot(zwep::WeaponDef* def, zwep::Projectile* shot) {
  ++counts_.shot_updates;
  shot->state = 1;
  use_shot_zone(*shot);
  if (shot->health == 0) {
    if (def->destroy_animation) {
      const float at[9] = {shot->position.x, shot->position.y, shot->position.z, 0, 0, 0, 0, 0, 0};
      if (zwep::hit_hooks().effect) zwep::hit_hooks().effect(def->destroy_animation, at);
    } else {
      zwep::air_burst(def, shot);
    }
    shot->state = 0;
    return;
  }
  zwep::Vec3f3 move{};
  if ((def->flags & zwep::kLockOn) && shot->target_at) zwep::home(def, shot);
  zwep::step(def, shot, &move);
  if (shot->state != 1) return;
  shot->next_position = {shot->position.x + move.x, shot->position.y + move.y,
                         shot->position.z + move.z};
  zwep::hide_shooter(def, shot);
  if (zwep::HitRecord* found = zwep::collide(def, shot, &shot->next_position))
    zwep::hit(def, shot, found);
  zwep::show_shooter(def, shot);
}

// zwep::commit, leaving out the shots that lag.
void ShotDriver::commit_shots(zwep::WeaponDef& def, uint64_t sample) {
  zwep::Projectile** link = &def.active;
  while (zwep::Projectile* shot = *link) {
    Record* record = find(shot);
    if (!record) return;
    if (shot->state == 0) {
      *link = shot->next;
      zwep::retire(&def, shot);
      forget(*record);
      continue;
    }
    if (record->updated == sample) {
      commit(shot, *record);
      if (def.flags & zwep::kFlyoutHealth) moved_shootable_.push_back(shot);
    }
    link = &shot->next;
  }
}

void ShotDriver::forget(Record& record) {
  scheduler_.remove_dependency(record.dependency);
  record = Record{};
}

// --- Calls from the rest of the world ---

void ShotDriver::spawned(zwep::WeaponDef& def) {
  if (stage_ == Stage::kCommitting) return stop(Halt::kWrongTime);
  if (!is_weapon_supported(def)) return;
  std::vector<zwep::WeaponDef>& defs = zwep::state().defs;
  const size_t def_index = static_cast<size_t>(&def - defs.data());
  std::vector<zwep::Projectile*> added;  // newest first, as spawn puts them on the list
  for (zwep::Projectile* shot = def.active; shot; shot = shot->next) {
    const size_t slot = static_cast<size_t>(shot - zwep::state().pool.data());
    if (slot >= records_.size()) return stop(Halt::kUnknownShot);
    Record& record = records_[slot];
    if (record.in_flight) break;
    const auto dependency = scheduler_.add_dependency();
    if (!dependency) return;
    record = Record{};
    record.in_flight = true;
    record.def = &def;
    record.dependency = *dependency;
    // A shot born in the updates of a definition the tick has passed (or is in: it
    // goes to the front) is not updated this sample, yet is committed: LB-X pellets.
    if (stage_ == Stage::kUpdating && def_index <= updating_def_) record.passed = sample_;
    record.updated = last_due_update(record);
    record.committed = last_due_commit();
    record.first_update = record.updated + 1;
    added.push_back(shot);
  }
  // Its slot still counts as flying: the shot before it ended unreported.
  if (added.empty()) return stop(Halt::kUnknownShot);
  for (zwep::Projectile* shot : added) set_wake(shot, *find(shot));
  if (!(def.flags & zwep::kFlyoutHealth)) return;
  for (zwep::Projectile* shot : added) space_changed(shot->node, shot->position, kShootableRadius);
}

void ShotDriver::before_target_moves(const zwep::Vec3f3* target_at) {
  for_each_shot([&](zwep::Projectile* shot, Record& record) {
    if (shot->target_at == target_at) catch_up(shot, record);
  });
}

void ShotDriver::before_lock_dropped(zwep::Handle entity) {
  for_each_shot([&](zwep::Projectile* shot, Record& record) {
    if (shot->lock_entity == entity) catch_up(shot, record);
  });
}

void ShotDriver::before_draw() {
  check_draws();
  catch_up_drifting();
  may_draw_ = true;
}

void ShotDriver::before_space_changes() {
  // Skipped samples have nothing to do with space, but their audit must see it
  // as it was.
  if (mode_ == Mode::kAudit) read_all();
}

void ShotDriver::space_changed(zwep::Handle node, const zwep::Vec3f3& centre, float radius) {
  for_each_shot([&](zwep::Projectile* shot, Record& record) {
    if (shot == updating_shot_ || shot->node == node) return;
    bool is_affected = distance(centre, record.room_centre) - radius <= record.room;
    // A recorded static hit no longer counts once its node has moved.
    for (int i = shot->static_next; is_straight(*shot) && i < shot->statics.count; ++i)
      is_affected = is_affected || shot->statics.rec[i].node == node;
    if (!is_affected) return;
    catch_up(shot, record);
    set_wake(shot, record);
  });
}

void ShotDriver::camera_zone_changed() {
  for_each_shot([&](zwep::Projectile* shot, Record& record) {
    if ((shot->zone & 0xff) != 4) return;
    catch_up(shot, record);
    set_wake(shot, record);
  });
}

void ShotDriver::shot_changed(zwep::Projectile* shot) {
  const size_t slot = static_cast<size_t>(shot - zwep::state().pool.data());
  if (slot >= records_.size() || !records_[slot].in_flight || shot == updating_shot_) return;
  catch_up(shot, records_[slot]);
  set_wake(shot, records_[slot]);
}

void ShotDriver::beams_changed() {
  if (stage_ != Stage::kBefore && stage_ != Stage::kAfter) return stop(Halt::kWrongTime);
  bool is_beam_firing = false;
  for (const zwep::WeaponDef& def : zwep::state().defs)
    is_beam_firing = is_beam_firing || ((def.flags & zwep::kBeam) && def.beams);
  if (!is_beam_firing) return scheduler_.cancel(beam_dependency_);
  const uint64_t next_tick = stage_ == Stage::kBefore ? sample_ : sample_ + 1;
  scheduler_.request(beam_dependency_, WorkKey{next_tick, Phase::kActionLists, kActionList});
}

void ShotDriver::kill_all() {
  if (stage_ != Stage::kBefore && stage_ != Stage::kAfter) return stop(Halt::kWrongTime);
  read_all();
  read_radar();  // it keeps the shots of the last tick, dead or not
  zwep::kill_all();
  for (Record& record : records_)
    if (record.in_flight) forget(record);
}

void ShotDriver::read(zwep::Projectile* shot) {
  const size_t slot = static_cast<size_t>(shot - zwep::state().pool.data());
  if (slot < records_.size() && records_[slot].in_flight) catch_up(shot, records_[slot]);
}

void ShotDriver::read_all() {
  for_each_shot([&](zwep::Projectile* shot, Record& record) { catch_up(shot, record); });
}

void ShotDriver::read_radar() {
  const uint64_t last_tick = stage_ == Stage::kBefore ? sample_ - 1 : sample_;
  if (radar_sample_ == last_tick) return;
  // No visit in that sample, so nothing ended in it: it listed every shot
  // that was flying.
  mech3::radar_clear();
  radar_sample_ = last_tick;
  for_each_shot([&](zwep::Projectile* shot, Record& record) {
    if (shot->tick && record.first_update <= last_tick) shot->tick(shot);
  });
}

}  // namespace physics_shots
