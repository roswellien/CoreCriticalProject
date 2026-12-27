#pragma once
#include <cstdint>
#include <functional>
#include <vector>

#include "gamez/zweapon/zweapon.h"
#include "physics_scheduler.h"

// Test only (#1155, PR 3 of 5): the weapons' tick (zwep::tick) run only on the
// samples where a shot can meet something. The game does not use it; missions
// still tick every weapon every 1/30 s step (docs/fixed-step.md).
//
// Between those samples a shot lags: its state is that of an earlier sample and
// the rest is worked out, exactly, when something asks. Three rules keep that
// the same as the original:
//  1. A shot is woken no later than the first sample where it could reach its
//     range, a hit recorded at its spawn, or anything a query could return.
//  2. What a shot reads may only change after the shot has caught up. So whoever
//     changes or reads the world tells the driver, with the calls below.
//  3. Shots that are due run in the original's order: definitions in table order,
//     the newest shot first, every update before any commit.
namespace physics_shots {

enum class Halt {
  kNone,
  kUnsupportedWeapon,  // a definition flag no shipped weapon uses (unsupported_weapon)
  kUnknownShot,        // a shot in flight nobody reported, or a slot reused unreported
  kUnannouncedDraw,    // a random number drawn before the drifting missiles had theirs
  kMissedEvent,        // a skipped sample had something in it: a movement bound was wrong
  kStepChanged,        // the fixed step's length changed
  kWrongTime,          // a call while the driver could not take it
};

enum class Mode {
  kNormal,
  kAudit,  // also makes the collision checks of every skipped sample, to prove rule 1
};

// How far from `from` everything is that a query for this shot could return:
// water included, its own shooter left out. Any other shooter counts even while its
// intersect flag is off: that lasts only for one of its own shots' checks. May report
// less room than there is, never more. A shot without a zone sees run_state().tick_zone, the
// camera's.
using ClearSpace = std::function<double(const zwep::WeaponDef& def, const zwep::Projectile& shot,
                                        const zwep::Vec3f3& from)>;

struct WorkCounts {
  uint32_t visits = 0;         // samples the weapon list ran at all
  uint32_t shot_updates = 0;   // full updates of one shot, with their collision checks
  uint32_t skipped_steps = 0;  // samples worked out one by one, without checks
  uint32_t jump_rounds = 0;    // additions rounds of the exact jumps
};

class ShotDriver {
 public:
  // The weapons' place in a sample: the weapon_tick object is on action list 3.
  static constexpr int kActionList = 3;
  // Scheduler dependencies needed beside one per slot of the shot pool.
  static constexpr size_t kExtraDependencies = 1;

  ShotDriver(physics_scheduler::Scheduler& scheduler, ClearSpace clear_space, Mode mode);

  // Call first in every scheduler visit. Before a visit for the weapons' own
  // list, use visit() instead.
  void arrive(const physics_scheduler::WorkKey& key);
  // The weapons' tick for one sample.
  void visit(const physics_scheduler::WorkKey& key);

  // --- Calls for whoever changes the world ---

  // After one or more zwep::spawn calls for a definition that gave a shot. Call
  // before_draw() first: some weapons turn their muzzle flash at random.
  void spawned(zwep::WeaponDef& def);
  void before_target_moves(const zwep::Vec3f3* target_at);
  void before_lock_dropped(zwep::Handle entity);
  // Anything else that may draw from the shared random numbers.
  void before_draw();
  // Around a change to what a query returns near a place: something moved there,
  // appeared, or was switched on. Leaving a place needs no call for the old one.
  // `node` is one the queries return: when a mech moves, all its stamped parts count.
  void before_space_changes();
  void space_changed(zwep::Handle node, const zwep::Vec3f3& centre, float radius);
  void camera_zone_changed();
  void shot_changed(zwep::Projectile* shot);  // its health, by an anti-missile system
  void beams_changed();                       // after one started or stopped
  void kill_all();                            // in place of zwep::kill_all

  // --- Calls for whoever reads the shots ---
  // A radar entry can outlive its shot: read() and shot_changed() then do nothing.

  void read(zwep::Projectile* shot);
  void read_all();
  // The radar's list as the last weapon tick left it (before radar_clear).
  void read_radar();

  Halt halt() const { return halt_; }
  const zwep::WeaponDef* unsupported_weapon() const { return unsupported_weapon_; }
  const WorkCounts& counts() const { return counts_; }

 private:
  // What the driver keeps for each slot of the pool. A sample's update and its
  // commit are counted apart, because a tick updates every shot before it commits any.
  struct Record {
    bool in_flight = false;
    zwep::WeaponDef* def = nullptr;
    physics_scheduler::Dependency dependency;
    uint64_t updated = 0;  // the last sample its update has run for
    uint64_t committed = 0;
    uint64_t first_update = 0;  // the first sample it flies in
    uint64_t passed = 0;        // the last sample whose tick went past it
    uint64_t wake = 0;
    zwep::Vec3f3 room_centre{};  // it stays within `room` of here until it wakes
    double room = 0;
  };
  // How far the current sample's weapon tick has got.
  enum class Stage { kBefore, kUpdating, kCommitting, kAfter };

  void stop(Halt reason);
  bool is_weapon_supported(const zwep::WeaponDef& def);
  // Null, after a halt, for a shot nobody reported.
  Record* find(zwep::Projectile* shot);
  template <typename Visit>
  void for_each_shot(Visit visit);

  uint64_t last_due_update(const Record& record) const;
  uint64_t last_due_commit() const;
  void catch_up(zwep::Projectile* shot, Record& record);
  void catch_up_drifting();
  void jump(zwep::Projectile* shot, Record& record, uint32_t samples);
  void fly_unchecked(zwep::Projectile* shot, Record& record);
  void commit(zwep::Projectile* shot, Record& record);
  void audit(zwep::Projectile* shot, const Record& record);

  void set_wake(zwep::Projectile* shot, Record& record);
  uint32_t samples_without_event(zwep::Projectile* shot, const Record& record,
                                 const zwep::Vec3f3& from) const;

  void update_shots(zwep::WeaponDef& def, uint64_t sample);
  void update_shot(zwep::WeaponDef* def, zwep::Projectile* shot);
  void commit_shots(zwep::WeaponDef& def, uint64_t sample);
  void forget(Record& record);
  void check_draws();

  physics_scheduler::Scheduler& scheduler_;
  ClearSpace clear_space_;
  Mode mode_;
  std::vector<Record> records_;
  physics_scheduler::Dependency beam_dependency_;
  float dt_;
  uint64_t sample_ = 0;
  Stage stage_ = Stage::kAfter;
  size_t updating_def_ = 0;
  zwep::Projectile* updating_shot_ = nullptr;
  uint64_t radar_sample_ = 0;
  uint32_t random_state_;
  bool may_draw_ = false;
  std::vector<zwep::Projectile*> moved_shootable_;
  Halt halt_ = Halt::kNone;
  const zwep::WeaponDef* unsupported_weapon_ = nullptr;
  WorkCounts counts_;
};

}  // namespace physics_shots
