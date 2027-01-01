#pragma once
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gamez/zweapon/zweapon.h"
#include "mech3/weapon.h"
#include "physics_scheduler.h"
#include "physics_shots.h"

// Test only (#1155): a small world to fire the shipped weapons in, run either by
// the original's tick every sample or by the on-demand ShotDriver. Both write
// down what a player could notice, in the same form, to be compared.
namespace physics_firing_range {

// One traced value. Observations count from 0 and never go back.
using Record = std::function<void(uint32_t observation, const char* phase, const char* object,
                                  const char* field, uint32_t bits)>;

enum class Role { kReference, kCandidate, kAuditedCandidate };

// A mistake a candidate's surroundings could make; the comparison or the driver
// must catch each one.
enum class Fault {
  kNone,
  kTargetMovesUnreported,
  kDrawUnreported,
  kSpawnUnreported,
  kMoveUnreported,
  kZoneChangeUnreported,
  kRadarReadUnreported,
  kShotDownUnreported,
  kWaterLeftOut,     // the clear space ignores water
  kHiddenLeftOut,    // it ignores a shooter hidden for its own shot's hit
  kOneSampleTooFar,  // the clear space is one sample's flight too large
};

// The weapons, in the order of the shipped table (weapons.zrd): it decides who
// goes first in a sample.
enum Weapon : size_t {
  kLaser,
  kPpc,
  kLbxPellet,
  kLbx,
  kAc10,
  kMachineGun,
  kLrm,
  kSrm,
  kStreak,
  kNarc,
  kBigLrm,
  kTagMissile,
  kTag,
  kWeaponCount
};

enum class Surface { kGround, kWater };

// Something in the scene graph: a panel, a shooter or a shot.
struct SceneNode {
  uint32_t id = 0;
  bool can_be_hit = true;
  zwep::Vec3f3 place{};
  zwep::Vec3f3 turn{};
  int32_t last_moved = 0;                 // node +0xc4
  zwep::Projectile* shot_down = nullptr;  // a shootable missile's own shot
};

// A flat rectangle across one axis: a wall, a floor, water or a mech's plate.
struct Panel {
  SceneNode node;
  int axis = 0;  // it stands at low[axis]; high[axis] is the same
  std::array<float, 3> low{};
  std::array<float, 3> high{};
  Surface surface = Surface::kGround;
  bool is_active = true;
  uint32_t zone = 0;  // 0: seen from every zone
  bool takes_damage = false;
  bool draws_when_hit = false;
  bool dies_when_hit = false;
  std::function<void()> when_hit;
};

struct Target {
  zwep::Vec3f3 at{};
  int32_t is_locked = 1;
  zwep::LockRef lock;
};

struct FireOptions {
  Panel* shooter = nullptr;  // null: one no query ever returns
  Target* target = nullptr;
  bool has_fcs = false;
  bool is_on_radar = false;
  zwep::Vec3f3 shooter_velocity{};
  std::optional<uint32_t> zone;
};

class FiringRange {
 public:
  FiringRange(Role role, Fault fault, Record record, size_t pool_size, size_t extra_weapons = 0);
  ~FiringRange();
  FiringRange(const FiringRange&) = delete;
  FiringRange& operator=(const FiringRange&) = delete;

  // --- The script: what happens when ---

  // On an action list of a sample; list 3 is the weapons' own.
  void at(uint32_t sample, int action_list, std::function<void()> action);
  // Everything compared, after a sample's lists have run.
  void observe_at(std::vector<uint32_t> samples);
  // Admits this many samples at each advance.
  void run(const std::vector<uint32_t>& admissions);

  // --- The world ---

  Panel& add_wall(float x);  // across the way to +x
  Panel& add_floor(float y, float from_x, float to_x);
  Target& add_target(const zwep::Vec3f3& at);
  void set_ground(std::function<std::optional<float>(const zwep::Vec3f3& at)> height);
  void count_frames() { counts_frames_ = true; }
  zwep::WeaponDef& weapon(size_t index) { return zwep::state().defs[index]; }
  zwep::WeaponDef* tag_strike_weapon() { return types_[kTag].strike_weapon; }

  // --- What the script, or something hit, may do ---

  zwep::Projectile* fire(Weapon weapon, const zwep::Vec3f3& muzzle, const zwep::Vec3f3& direction,
                         const FireOptions& options = {});
  void move_panel(Panel& panel, int axis, float to);
  void switch_panel(Panel& panel, bool is_active);
  void set_camera_zone(uint32_t zone);
  void move_target(Target& target, const zwep::Vec3f3& to);
  void drop_lock(Target& target);
  void draw(const char* who);
  void shoot_down_nearest(const zwep::Vec3f3& from);  // an anti-missile system
  void kill_all();
  void change_ground(std::function<std::optional<float>(const zwep::Vec3f3& at)> height,
                     const zwep::Vec3f3& centre, float radius);
  zwep::Beam* start_beam(Weapon weapon, const zwep::Vec3f3& muzzle, const zwep::Vec3f3& direction);
  void stop_beam(zwep::Beam* beam);

  // Null for the reference.
  const physics_shots::ShotDriver* driver() const { return driver_.get(); }
  const physics_scheduler::Scheduler& scheduler() const { return scheduler_; }
  uint32_t segment_queries() const { return segment_queries_; }
  void record_work();

 private:
  struct Muzzle {
    zwep::Vec3f3 at;
    zwep::Vec3f3 direction;
  };

  static FiringRange& current();
  void make_weapons(size_t extra_weapons);
  void set_hooks();

  bool is_candidate() const { return driver_ != nullptr; }
  void enter_sample(uint32_t sample);
  void run_actions(const physics_scheduler::WorkKey& key);
  void request_next_action();
  void visit(const physics_scheduler::WorkKey& key);
  void run_original_sample();
  void report_new_shots(zwep::WeaponDef& def, const zwep::Projectile* head_before);

  void observe();
  void record_shot(const zwep::Projectile& shot);
  void event(const char* kind, uint32_t what, const zwep::Vec3f3& at);
  void value(const char* phase, const char* object, const char* field, uint32_t bits);
  void vector(const char* phase, const char* object, const char* field, const zwep::Vec3f3& v);
  uint32_t node_id(zwep::Handle node) const;
  uint32_t shot_id(const zwep::Projectile* shot) const;

  bool is_seen(const Panel& panel, uint32_t zone) const;
  int find_hits(const zwep::Vec3f3& from, const zwep::Vec3f3& to, zwep::HitList* out);
  int find_near(const zwep::Vec3f3& at, float radius, zwep::HitList* out);
  double clear_space(const zwep::WeaponDef& def, const zwep::Projectile& shot,
                     const zwep::Vec3f3& from) const;
  uint32_t call_panel(Panel& panel, zwep::WeaponDef* def, zwep::HitRecord* hit, float damage);
  void change_space(Panel& panel, const std::function<void()>& change);

  const Fault fault_;
  const Record record_;
  zwep::State saved_state_;
  zwep::HitState saved_hit_state_;
  zwep::RunState saved_run_state_;
  zwep::FireState saved_fire_state_;
  zwep::HitHooks saved_hit_hooks_;
  zwep::RunHooks saved_run_hooks_;
  uint32_t saved_zone_;
  uint32_t saved_random_;

  std::array<mech3::WeaponType, kWeaponCount> types_;
  std::array<std::array<zwep::Effect, zwep::kSoilCount>, kWeaponCount> impacts_{};
  std::deque<Panel> panels_;  // these three hand out references that must stay valid
  std::deque<Target> targets_;
  std::deque<Muzzle> muzzles_;
  std::vector<SceneNode> shot_nodes_;
  SceneNode shooter_;
  std::function<std::optional<float>(const zwep::Vec3f3&)> ground_;
  bool counts_frames_ = false;

  // The queries' settings, as cls_di.c keeps them.
  bool only_moved_ = false;
  uint32_t moved_since_ = 0;

  std::map<physics_scheduler::WorkKey, std::vector<std::function<void()>>> script_;
  physics_scheduler::Scheduler scheduler_;
  physics_scheduler::Dependency script_dependency_;
  std::unique_ptr<physics_shots::ShotDriver> driver_;
  uint32_t sample_ = 0;
  uint32_t admitted_samples_ = 0;
  uint32_t observation_ = 0;
  uint32_t segment_queries_ = 0;
};

}  // namespace physics_firing_range
