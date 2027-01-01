#include "physics_firing_range.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "check.h"
#include "crt/msvc_rand.h"
#include "gamez/zutil/zfix.h"

namespace physics_firing_range {
namespace {

using physics_scheduler::Phase;
using physics_scheduler::WorkKey;
using physics_shots::ShotDriver;

constexpr float kDt = static_cast<float>(1.0 / 30.0);
constexpr float kPanelHalfSize = 200.0f;
constexpr float kShootableRadius = 1.0f;
// A node's stamp is the step it moved in plus this (object3d.cpp).
constexpr int32_t kMovedStampOffset = 160;
constexpr size_t kLargestScript = 1;  // one dependency asks for the next action

FiringRange* g_range = nullptr;  // the hooks are plain functions

// Surfaces, as the soil hook reads a material.
int32_t g_ground_material = zwep::kSoilDefault;
int32_t g_water_material = zwep::kSoilWater;

// Handles for effects and sounds: only told apart, never followed.
enum Media : uintptr_t {
  kImpact = 1,
  kSplash,
  kMinimumRange,
  kShotDown,
  kImpactSound,
  kMuzzleFlash
};
zwep::Handle media(uintptr_t which, size_t weapon) {
  return reinterpret_cast<zwep::Handle>(which + 16 * (weapon + 1));
}

// The flags and flight numbers of weapons.zrd (1.2), in table order. Not from the
// table: the damage, the beams' speed, and the TAG laser's hold time.
struct Shipped {
  const char* key;
  uint32_t flags;
  float velocity, acceleration, range, lock_on, turn_rate, turn_suspend_time, proximity;
};
constexpr uint32_t kMissile = zwep::kLockOn | zwep::kExpires | zwep::kShowOnRadar | zwep::kCrater;
constexpr uint32_t kLongMissile = kMissile | zwep::kRangeMinimum;
constexpr uint32_t kShortMissile = kMissile | zwep::kRandomDeviation;
constexpr std::array<Shipped, kWeaponCount> kShipped = {{
    {"Laser_Large", zwep::kBeam, 5, 0, 600, 0, 0, 0, 0},
    {"PPC", 0, 900, 0, 720, 0, 0, 0, 0},
    {"lb10xburst", 0, 400, 0, 520, 0, 0, 0, 0},
    {"LB10XAC", zwep::kDetonateAtRange, 400, 0, 30, 0, 0, 0, 0},
    {"AC10", 0, 400, 0, 450, 0, 0, 0, 0},
    {"MGUN", 0, 250, 0, 120, 0, 0, 0, 0},
    {"LRM10", kLongMissile, 400, 60, 800, 1, 0.25f, 0.1f, 30},
    {"SRM6", kShortMissile, 400, 40, 360, 1.3f, 0.75f, 0.05f, 30},
    {"StreakSRM6", kMissile, 500, 40, 480, 2.6f, 2, 0.005f, 30},
    {"NARC", zwep::kLockOn | zwep::kExpires, 500, 40, 1000, 1.5f, 1.5f, 0.005f, 0},
    {"LRM_BG", kLongMissile | zwep::kFlyoutHealth, 400, 60, 1340, 1, 0.125f, 0.1f, 30},
    {"TAG_MISSILE", zwep::kLockOn | zwep::kRandomDeviation | zwep::kShowOnRadar | zwep::kCrater,
     400, 60, 2000, 0.1f, 1, 0.05f, 30},
    {"TAG", zwep::kBeam | zwep::kDesignate, 5, 0, 600, 0, 0, 0, 0},
}};
constexpr float kTagHoldSeconds = 0.5f;

uint32_t float_bits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

std::array<float, 3> as_array(const zwep::Vec3f3& v) { return {v.x, v.y, v.z}; }

zwep::Vec3f3 nearest_point(const Panel& panel, const zwep::Vec3f3& at) {
  const std::array<float, 3> place = as_array(at);
  std::array<float, 3> nearest{};
  for (int axis = 0; axis < 3; ++axis)
    nearest[axis] = std::clamp(place[axis], panel.low[axis], panel.high[axis]);
  return {nearest[0], nearest[1], nearest[2]};
}

double distance(const zwep::Vec3f3& a, const zwep::Vec3f3& b) {
  const double x = static_cast<double>(a.x) - b.x;
  const double y = static_cast<double>(a.y) - b.y;
  const double z = static_cast<double>(a.z) - b.z;
  return std::sqrt(x * x + y * y + z * z);
}

float distance_squared(const zwep::Vec3f3& a, const zwep::Vec3f3& b) {
  const double length = distance(a, b);
  return static_cast<float>(length * length);
}

SceneNode* scene_node(zwep::Handle node) { return static_cast<SceneNode*>(node); }

}  // namespace

// --- Setting up ---

FiringRange& FiringRange::current() { return *g_range; }

FiringRange::FiringRange(Role role, Fault fault, Record record, size_t pool_size,
                         size_t extra_weapons)
    : fault_(fault),
      record_(std::move(record)),
      saved_state_(std::move(zwep::state())),
      saved_hit_state_(zwep::hit_state()),
      saved_run_state_(zwep::run_state()),
      saved_fire_state_(zwep::fire_state()),
      saved_hit_hooks_(zwep::hit_hooks()),
      saved_run_hooks_(zwep::run_hooks()),
      saved_zone_(zwep::query_zone()),
      saved_random_(crt::msvc_rand_state()),
      shot_nodes_(pool_size),
      scheduler_({pool_size + ShotDriver::kExtraDependencies + kLargestScript},
                 [this](const WorkKey& key) { visit(key); }) {
  g_range = this;
  crt::msvc_srand(1);
  zwep::state() = zwep::State{};
  zwep::hit_state() = zwep::HitState{};
  zwep::run_state() = zwep::RunState{};
  zwep::fire_state() = zwep::FireState{};
  zwep::hit_hooks() = zwep::HitHooks{};
  zwep::run_hooks() = zwep::RunHooks{};
  zwep::set_query_zone(1);
  zwep::hit_state().dt = kDt;
  shooter_.id = 1;

  zwep::State& state = zwep::state();
  state.pool.resize(pool_size);
  for (size_t slot = pool_size; slot-- > 0;) {
    shot_nodes_[slot].id = static_cast<uint32_t>(100 + slot);
    shot_nodes_[slot].can_be_hit = false;
    state.pool[slot].node = &shot_nodes_[slot];
    state.pool[slot].next = state.free_list;
    state.free_list = &state.pool[slot];
  }
  make_weapons(extra_weapons);
  set_hooks();
  mech3::radar_clear();

  if (role == Role::kReference) return;
  const auto mode =
      role == Role::kCandidate ? physics_shots::Mode::kNormal : physics_shots::Mode::kAudit;
  driver_ = std::make_unique<ShotDriver>(
      scheduler_,
      [this](const zwep::WeaponDef& def, const zwep::Projectile& shot, const zwep::Vec3f3& from) {
        return clear_space(def, shot, from);
      },
      mode);
  const auto script = scheduler_.add_dependency();
  EXPECT(script.has_value());
  script_dependency_ = script.value_or(physics_scheduler::Dependency{});
}

FiringRange::~FiringRange() {
  driver_.reset();
  for (zwep::WeaponDef& def : zwep::state().defs)
    while ((def.flags & zwep::kBeam) && def.beams) zwep::beam_free(def.beams);
  mech3::radar_clear();
  zwep::state() = std::move(saved_state_);
  zwep::hit_state() = saved_hit_state_;
  zwep::run_state() = saved_run_state_;
  zwep::fire_state() = saved_fire_state_;
  zwep::hit_hooks() = saved_hit_hooks_;
  zwep::run_hooks() = saved_run_hooks_;
  zwep::set_query_zone(saved_zone_);
  crt::msvc_srand(saved_random_);
  g_range = nullptr;
}

void FiringRange::make_weapons(size_t extra_weapons) {
  std::vector<zwep::WeaponDef>& defs = zwep::state().defs;
  defs.resize(kWeaponCount + extra_weapons);
  for (zwep::WeaponDef& def : defs) def.key = def.name = "idle";
  for (size_t index = 0; index < kWeaponCount; ++index) {
    const Shipped& shipped = kShipped[index];
    zwep::WeaponDef& def = defs[index];
    def.key = def.name = shipped.key;
    def.index = static_cast<int32_t>(index);
    def.flags = shipped.flags;
    def.velocity = shipped.velocity;
    def.acceleration = shipped.acceleration;
    def.range = shipped.range;
    def.lock_on = shipped.lock_on;
    def.turn_rate = def.pitch_rate = shipped.turn_rate;
    def.turn_suspend_time = shipped.turn_suspend_time;
    def.impact_proximity = shipped.proximity;
    def.impact_proximity_sq = shipped.proximity * shipped.proximity;
    def.damage = static_cast<float>(index + 1);
    def.beam_energy = 1;
    def.flyout_health = (def.flags & zwep::kFlyoutHealth) ? 1.0f : -1.0f;
    def.range_min[0] = 90;
    def.range_min[1] = 0.25f;
    def.impacts = impacts_[index].data();
    zwep::Effect& ground = impacts_[index][zwep::kSoilDefault];
    ground.animation = media(kImpact, index);
    ground.animation_min_range = media(kMinimumRange, index);
    ground.sound_count = 1;  // one sound still costs a random number
    ground.sounds[0] = media(kImpactSound, index);
    impacts_[index][zwep::kSoilWater].animation = media(kSplash, index);
    impacts_[index][zwep::kSoilWater].sound_count = (def.flags & zwep::kBeam) ? 1 : 0;
    impacts_[index][zwep::kSoilWater].sounds[0] = media(kImpactSound, index);
    def.type = &types_[index];
    types_[index].def = &def;
  }
  defs[kBigLrm].range_min[0] = 50;
  // These two turn their muzzle flash at random: firing them draws a number.
  for (const Weapon weapon : {kPpc, kMachineGun}) {
    defs[weapon].fire.flags = 1;
    defs[weapon].fire.animation = media(kMuzzleFlash, weapon);
  }
  defs[kLrm].destroy_animation = media(kShotDown, kLrm);
  defs[kTag].detonation_distance_sq = kTagHoldSeconds;

  // The game's own burst and air strike, with the driver told what they do.
  types_[kLbx].burst = &defs[kLbxPellet];
  types_[kLbx].burst_count = 3;
  types_[kLbx].burst_radius = 6;
  defs[kLbx].callback = [](zwep::WeaponDef* def, const zwep::HitRecord* hit,
                           zwep::Projectile* shot) {
    zwep::WeaponDef& pellets = current().weapon(kLbxPellet);
    const zwep::Projectile* const head_before = pellets.active;
    const uint32_t skip = mech3::burst(def, hit, shot);
    current().report_new_shots(pellets, head_before);
    return skip;
  };
  types_[kTag].strike_weapon = &defs[kTagMissile];
  defs[kTag].callback = [](zwep::WeaponDef* def, const zwep::HitRecord* hit,
                           zwep::Projectile* shot) {
    FiringRange& range = current();
    zwep::WeaponDef& missiles = range.weapon(kTagMissile);
    // Missiles of an earlier strike fly to the same strike_point.
    if (range.is_candidate()) range.driver_->before_target_moves(&def->type->strike_point);
    const zwep::Projectile* const head_before = missiles.active;
    const uint32_t skip = mech3::airstrike(def, hit, shot);
    range.report_new_shots(missiles, head_before);
    return skip;
  };
}

void FiringRange::report_new_shots(zwep::WeaponDef& def, const zwep::Projectile* head_before) {
  if (def.active == head_before) return;  // the pool was empty
  if (is_candidate() && fault_ != Fault::kSpawnUnreported) driver_->spawned(def);
}

void FiringRange::set_hooks() {
  using zwep::Handle;
  using zwep::HitList;
  using zwep::HitRecord;
  using zwep::Vec3f3;

  zwep::RunHooks& run = zwep::run_hooks();
  run.segment_list = [](const Vec3f3* a, const Vec3f3* b, HitList* out) -> int32_t {
    const int found = current().find_hits(*a, *b, out);
    out->count = static_cast<uint8_t>(found);
    return found ? 0 : 1;
  };
  run.segment = [](const Vec3f3* a, const Vec3f3* b, HitList* out) -> int32_t {
    ++current().segment_queries_;
    const int found = current().find_hits(*a, *b, out);
    out->total = static_cast<uint8_t>(found);
    out->count = 0;
    for (int i = 1; i < found; ++i)
      if (out->rec[i].distance_sq < out->rec[out->count].distance_sq)
        out->count = static_cast<uint8_t>(i);
    return found ? 0 : 1;
  };
  run.query_since = [](int32_t on, uint32_t frame) {
    current().only_moved_ = on != 0;
    current().moved_since_ = frame;
  };
  run.ground = [](const Vec3f3* at, HitList* out) {
    const FiringRange& range = current();
    const std::optional<float> height = range.ground_ ? range.ground_(*at) : 0.0f;
    out->count = height ? 1 : 0;
    if (height) out->rec[0].point = {at->x, *height, at->z};
  };
  run.node_frame = [](Handle node) { return scene_node(node)->last_moved; };
  run.set_translation = [](Handle node, float x, float y, float z) {
    if (!node) return;
    scene_node(node)->place = {x, y, z};
    scene_node(node)->last_moved = static_cast<int32_t>(current().sample_) + kMovedStampOffset;
  };
  run.set_rotation = [](Handle node, float x, float y, float z) {
    if (node) scene_node(node)->turn = {x, y, z};
  };
  run.set_shootable = [](Handle node, zwep::Projectile* shot) {
    scene_node(node)->shot_down = shot;
  };
  run.clear_handler = [](Handle node) { scene_node(node)->shot_down = nullptr; };
  run.sound_at = [](Handle sound, const Vec3f3* at, float) -> Handle {
    current().event("sound", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(sound)), *at);
    return nullptr;
  };

  zwep::HitHooks& hit = zwep::hit_hooks();
  hit.soil = [](Handle material) { return *static_cast<int32_t*>(material); };
  hit.node_handler = [](Handle node) -> uintptr_t {
    if (scene_node(node)->shot_down) return 1;
    for (const Panel& panel : current().panels_)
      if (&panel.node == node && panel.takes_damage) return reinterpret_cast<uintptr_t>(&panel);
    return 0;
  };
  hit.node_projectile = [](Handle node) { return scene_node(node)->shot_down; };
  hit.handler_live = [](uintptr_t) { return true; };
  hit.call_handler = [](uintptr_t handler, zwep::WeaponDef* def, HitRecord* record, float damage) {
    return current().call_panel(*reinterpret_cast<Panel*>(handler), def, record, damage);
  };
  hit.effect = [](Handle effect, const float args[9]) {
    current().event("effect", static_cast<uint32_t>(reinterpret_cast<uintptr_t>(effect)),
                    {args[0], args[1], args[2]});
  };
  hit.crater = [](zwep::WeaponDef* def, HitRecord* record, int32_t, zwep::Projectile*) -> int32_t {
    crt::msvc_rand();  // the game's craters draw their size
    current().event("crater", static_cast<uint32_t>(def->index), record->point);
    return 1;
  };
  hit.node_intersect = [](Handle node) { return !node || scene_node(node)->can_be_hit; };
  hit.set_intersect = [](Handle node, int32_t on) {
    if (node) scene_node(node)->can_be_hit = on != 0;
  };
  hit.query = [](Handle, const Vec3f3* at, float radius, HitList* out) -> int32_t {
    return current().find_near(*at, radius, out) ? 0 : 1;
  };
}

Panel& FiringRange::add_wall(float x) {
  Panel& panel = panels_.emplace_back();
  panel.node.id = static_cast<uint32_t>(1 + panels_.size());
  panel.axis = 0;
  panel.low = {x, -kPanelHalfSize, -kPanelHalfSize};
  panel.high = {x, kPanelHalfSize, kPanelHalfSize};
  return panel;
}

Panel& FiringRange::add_floor(float y, float from_x, float to_x) {
  Panel& panel = add_wall(from_x);
  panel.axis = 1;
  panel.low[1] = panel.high[1] = y;
  panel.high[0] = to_x;
  return panel;
}

Target& FiringRange::add_target(const zwep::Vec3f3& at) {
  Target& target = targets_.emplace_back();
  target.at = at;
  target.lock.entity = &target;
  target.lock.at = &target.at;
  return target;
}

void FiringRange::set_ground(std::function<std::optional<float>(const zwep::Vec3f3&)> height) {
  ground_ = std::move(height);
}

// --- Running ---

void FiringRange::at(uint32_t sample, int action_list, std::function<void()> action) {
  EXPECT(action_list != ShotDriver::kActionList);
  script_[WorkKey{sample, Phase::kActionLists, action_list}].push_back(std::move(action));
}

void FiringRange::observe_at(std::vector<uint32_t> samples) {
  for (const uint32_t sample : samples)
    script_[WorkKey{sample, Phase::kObservers, 0}].push_back([this] { observe(); });
}

void FiringRange::enter_sample(uint32_t sample) {
  sample_ = sample;
  if (counts_frames_) zwep::run_state().frame = sample + kMovedStampOffset;
}

void FiringRange::run_actions(const WorkKey& key) {
  const auto found = script_.find(key);
  if (found == script_.end()) return;
  for (const std::function<void()>& action : found->second) action();
}

void FiringRange::request_next_action() {
  if (!script_.empty()) scheduler_.request(script_dependency_, script_.begin()->first);
}

void FiringRange::visit(const WorkKey& key) {
  enter_sample(static_cast<uint32_t>(key.sample));
  const bool is_weapon_list =
      key.phase == Phase::kActionLists && key.priority == ShotDriver::kActionList;
  if (is_weapon_list) return driver_->visit(key);
  driver_->arrive(key);
  run_actions(key);
  script_.erase(key);
  request_next_action();
}

// The mission's sample as the game runs it now.
void FiringRange::run_original_sample() {
  for (int list = 0; list < physics_scheduler::kActionListCount; ++list) {
    run_actions(WorkKey{sample_, Phase::kActionLists, list});
    // The radar empties itself after the mechs of its list have read it.
    if (list == ShotDriver::kActionList - 1) mech3::radar_clear();
    if (list == ShotDriver::kActionList) zwep::tick();
  }
  run_actions(WorkKey{sample_, Phase::kObservers, 0});
}

void FiringRange::run(const std::vector<uint32_t>& admissions) {
  if (is_candidate()) request_next_action();
  for (const uint32_t samples : admissions) {
    const uint32_t end = admitted_samples_ + samples;
    if (is_candidate()) {
      scheduler_.advance(end);
    } else {
      for (uint32_t sample = admitted_samples_ + 1; sample <= end; ++sample) {
        enter_sample(sample);
        run_original_sample();
      }
    }
    admitted_samples_ = end;
  }
}

// --- Actions ---

zwep::Projectile* FiringRange::fire(Weapon weapon_index, const zwep::Vec3f3& muzzle,
                                    const zwep::Vec3f3& direction, const FireOptions& options) {
  zwep::FireState& settings = zwep::fire_state();
  if (options.target) zwep::set_lock(&options.target->is_locked, &options.target->lock);
  if (options.has_fcs) {
    settings.terrain_follow = 1;
    settings.track_scale[0] = settings.track_scale[1] = 2;
  }
  zwep::WeaponDef& def = weapon(weapon_index);
  if (is_candidate() && fault_ != Fault::kDrawUnreported) driver_->before_draw();
  const zwep::Projectile* const head_before = def.active;
  SceneNode* const shooter = options.shooter ? &options.shooter->node : &shooter_;
  const uint32_t* zone = options.zone ? &*options.zone : nullptr;
  zwep::Projectile* shot =
      zwep::spawn(&def, shooter, zone, &muzzle, &direction, &options.shooter_velocity, 0, nullptr);
  zwep::set_lock(nullptr, nullptr);
  if (shot && options.is_on_radar) shot->tick = mech3::radar_hostile;
  report_new_shots(def, head_before);
  return shot;
}

void FiringRange::change_space(Panel& panel, const std::function<void()>& change) {
  const bool is_reported = is_candidate() && fault_ != Fault::kMoveUnreported;
  if (is_reported) driver_->before_space_changes();
  change();
  if (!is_reported) return;
  const zwep::Vec3f3 centre{(panel.low[0] + panel.high[0]) / 2, (panel.low[1] + panel.high[1]) / 2,
                            (panel.low[2] + panel.high[2]) / 2};
  const zwep::Vec3f3 corner{panel.high[0], panel.high[1], panel.high[2]};
  driver_->space_changed(&panel.node, centre, static_cast<float>(distance(centre, corner)) + 1);
}

void FiringRange::move_panel(Panel& panel, int axis, float to) {
  change_space(panel, [&] {
    const float by = to - panel.low[axis];
    panel.low[axis] += by;
    panel.high[axis] += by;
    panel.node.last_moved = static_cast<int32_t>(sample_) + kMovedStampOffset;
  });
}

void FiringRange::switch_panel(Panel& panel, bool is_active) {
  change_space(panel, [&] { panel.is_active = is_active; });
}

void FiringRange::set_camera_zone(uint32_t zone) {
  const bool is_reported = is_candidate() && fault_ != Fault::kZoneChangeUnreported;
  if (is_reported) driver_->before_space_changes();
  zwep::set_query_zone(zone);
  if (is_reported) driver_->camera_zone_changed();
}

void FiringRange::move_target(Target& target, const zwep::Vec3f3& to) {
  if (is_candidate() && fault_ != Fault::kTargetMovesUnreported)
    driver_->before_target_moves(&target.at);
  target.at = to;
}

void FiringRange::drop_lock(Target& target) {
  if (is_candidate()) driver_->before_lock_dropped(&target);
  zwep::forget_lock(&target);
}

void FiringRange::draw(const char* who) {
  if (is_candidate() && fault_ != Fault::kDrawUnreported) driver_->before_draw();
  value("random", who, "draw_i32", static_cast<uint32_t>(crt::msvc_rand()));
}

void FiringRange::shoot_down_nearest(const zwep::Vec3f3& from) {
  if (is_candidate()) {
    if (fault_ != Fault::kRadarReadUnreported) driver_->read_radar();
    for (const mech3::RadarBlip* blip : mech3::radar_blips()) driver_->read(blip->shot);
  }
  mech3::Ams system(150, 0, 100);
  const bool has_target = system.find(1, &from);
  zwep::Projectile* const target = system.target;
  value("radar", "ams", "target_u32", has_target ? shot_id(target) : 0);
  if (!has_target) return;
  system.fire(1);
  if (is_candidate() && fault_ != Fault::kShotDownUnreported) driver_->shot_changed(target);
}

void FiringRange::kill_all() {
  if (is_candidate()) return driver_->kill_all();
  zwep::kill_all();
}

void FiringRange::change_ground(std::function<std::optional<float>(const zwep::Vec3f3&)> height,
                                const zwep::Vec3f3& centre, float radius) {
  if (is_candidate()) driver_->before_space_changes();
  ground_ = std::move(height);
  if (is_candidate()) driver_->space_changed(nullptr, centre, radius);
}

zwep::Beam* FiringRange::start_beam(Weapon weapon_index, const zwep::Vec3f3& muzzle,
                                    const zwep::Vec3f3& direction) {
  const Muzzle& from = muzzles_.emplace_back(Muzzle{muzzle, direction});
  zwep::Beam* beam =
      zwep::beam_make(&weapon(weapon_index), &shooter_, nullptr, &from.at, &from.direction, 1);
  zwep::beam_start(beam);
  if (is_candidate()) driver_->beams_changed();
  return beam;
}

void FiringRange::stop_beam(zwep::Beam* beam) {
  zwep::beam_stop(beam);
  zwep::beam_free(beam);
  if (is_candidate()) driver_->beams_changed();
}

// --- The scene's queries ---

bool FiringRange::is_seen(const Panel& panel, uint32_t zone) const {
  return panel.is_active && panel.node.can_be_hit && (panel.zone == 0 || panel.zone == zone);
}

int FiringRange::find_hits(const zwep::Vec3f3& from, const zwep::Vec3f3& to, zwep::HitList* out) {
  const std::array<float, 3> start = as_array(from);
  const std::array<float, 3> end = as_array(to);
  int found = 0;
  const auto add = [&](SceneNode& node, const zwep::Vec3f3& point, int32_t* material) {
    if (only_moved_ && node.last_moved <= static_cast<int32_t>(moved_since_)) return;
    zwep::HitRecord& hit = out->rec[found++];
    hit = zwep::HitRecord{};
    hit.point = point;
    hit.distance_sq = distance_squared(from, point);
    hit.material = material;
    hit.node = &node;
  };
  for (Panel& panel : panels_) {
    if (!is_seen(panel, zwep::query_zone())) continue;
    const float before = panel.low[panel.axis] - start[panel.axis];
    const float after = panel.low[panel.axis] - end[panel.axis];
    const bool is_crossed = (before > 0 && after <= 0) || (before < 0 && after >= 0);
    if (!is_crossed) continue;
    const float part = before / (before - after);
    std::array<float, 3> point{};
    bool is_inside = true;
    for (int axis = 0; axis < 3; ++axis) {
      point[axis] = start[axis] + (end[axis] - start[axis]) * part;
      if (axis == panel.axis) point[axis] = panel.low[axis];
      is_inside = is_inside && panel.low[axis] <= point[axis] && point[axis] <= panel.high[axis];
    }
    if (is_inside)
      add(panel.node, {point[0], point[1], point[2]},
          panel.surface == Surface::kWater ? &g_water_material : &g_ground_material);
  }
  for (SceneNode& node : shot_nodes_) {
    if (!node.shot_down || !node.can_be_hit) continue;
    // The point of the segment nearest the missile.
    const double dx = static_cast<double>(end[0]) - start[0];
    const double dy = static_cast<double>(end[1]) - start[1];
    const double dz = static_cast<double>(end[2]) - start[2];
    const double along = (node.place.x - start[0]) * dx + (node.place.y - start[1]) * dy +
                         (node.place.z - start[2]) * dz;
    const double part = std::clamp(along / (dx * dx + dy * dy + dz * dz), 0.0, 1.0);
    const zwep::Vec3f3 point{static_cast<float>(start[0] + dx * part),
                             static_cast<float>(start[1] + dy * part),
                             static_cast<float>(start[2] + dz * part)};
    if (distance(point, node.place) <= kShootableRadius) add(node, point, &g_ground_material);
  }
  return found;
}

int FiringRange::find_near(const zwep::Vec3f3& at, float radius, zwep::HitList* out) {
  int found = 0;
  const auto add = [&](SceneNode& node, const zwep::Vec3f3& point) {
    if (distance(at, point) > radius) return;
    zwep::HitRecord& hit = out->rec[found++];
    hit = zwep::HitRecord{};
    hit.point = point;
    hit.distance_sq = distance_squared(at, point);
    hit.material = &g_ground_material;
    hit.node = &node;
  };
  for (Panel& panel : panels_)
    if (is_seen(panel, zwep::query_zone())) add(panel.node, nearest_point(panel, at));
  for (SceneNode& node : shot_nodes_)
    if (node.shot_down && node.can_be_hit) add(node, node.place);
  out->count = static_cast<uint8_t>(found);
  return found;
}

// What PR 4 will ask the mission's world. For a straight shot only what moved
// after its static cast counts (zwep::collide).
double FiringRange::clear_space(const zwep::WeaponDef&, const zwep::Projectile& shot,
                                const zwep::Vec3f3& from) const {
  double nearest = std::numeric_limits<double>::infinity();
  const bool has_no_zone = (shot.zone & 0xff) == 4;
  const uint32_t zone = has_no_zone ? zwep::run_state().tick_zone : shot.zone;
  const auto counts = [&](const SceneNode& node) {
    return !shot.static_hits || node.last_moved > static_cast<int32_t>(shot.static_frame);
  };
  for (const Panel& panel : panels_) {
    // Not is_seen: a shooter in the middle of its own hit is hidden, but not for long.
    const bool is_in_sight = panel.is_active && (panel.zone == 0 || panel.zone == zone);
    if (!is_in_sight || &panel.node == shot.owner || !counts(panel.node)) continue;
    if (fault_ == Fault::kHiddenLeftOut && !panel.node.can_be_hit) continue;
    if (fault_ == Fault::kWaterLeftOut && panel.surface == Surface::kWater) continue;
    nearest = std::min(nearest, distance(from, nearest_point(panel, from)));
  }
  for (const SceneNode& node : shot_nodes_)
    if (node.shot_down && &node != shot.node && counts(node))
      nearest = std::min(nearest, distance(from, node.place) - kShootableRadius);
  if (fault_ == Fault::kOneSampleTooFar) nearest += shot.max_speed * kDt;
  return std::max(nearest, 0.0);
}

uint32_t FiringRange::call_panel(Panel& panel, zwep::WeaponDef* def, zwep::HitRecord* hit,
                                 float damage) {
  event("damage", panel.node.id, hit->point);
  value("event", "damage", "weapon_u32", static_cast<uint32_t>(def->index));
  value("event", "damage", "damage_f32", float_bits(damage));
  // What Mech::TakeDamage reads.
  zwep::HitState& state = zwep::hit_state();
  value("event", "damage", "attacker_u32", node_id(state.attacker));
  vector("event", "damage", "from", state.shot_from);
  vector("event", "damage", "to", state.shot_to);
  state.health_after = panel.dies_when_hit ? 0.0f : 0.5f;
  if (panel.dies_when_hit) {
    state.killed = &panel.node;
    state.killed_at = hit;
  }
  if (panel.draws_when_hit) draw("handler");
  if (panel.when_hit) panel.when_hit();
  return 0;
}

// --- What is compared ---

void FiringRange::value(const char* phase, const char* object, const char* field, uint32_t bits) {
  record_(observation_, phase, object, field, bits);
}

void FiringRange::vector(const char* phase, const char* object, const char* field,
                         const zwep::Vec3f3& v) {
  const std::array<float, 3> parts = as_array(v);
  static const char* const kAxes[3] = {"x", "y", "z"};
  for (int axis = 0; axis < 3; ++axis)
    value(phase, object, (std::string(field) + "_" + kAxes[axis] + "_f32").c_str(),
          float_bits(parts[axis]));
}

void FiringRange::event(const char* kind, uint32_t what, const zwep::Vec3f3& at) {
  value("event", kind, "sample_u32", sample_);
  value("event", kind, "what_u32", what);
  vector("event", kind, "at", at);
}

uint32_t FiringRange::node_id(zwep::Handle node) const { return node ? scene_node(node)->id : 0; }

uint32_t FiringRange::shot_id(const zwep::Projectile* shot) const {
  return shot ? static_cast<uint32_t>(shot - zwep::state().pool.data()) + 1 : 0;
}

void FiringRange::record_shot(const zwep::Projectile& shot) {
  const std::string name = "shot_" + std::to_string(shot_id(&shot));
  const char* object = name.c_str();
  const SceneNode& node = *scene_node(shot.node);
  vector("state", object, "position", shot.position);
  vector("state", object, "next", shot.next_position);
  vector("state", object, "velocity", shot.velocity);
  vector("state", object, "direction", shot.direction);
  vector("state", object, "deviation", shot.deviation);
  vector("state", object, "drift", shot.drift);
  vector("state", object, "node", node.place);
  vector("state", object, "node_turn", node.turn);
  value("state", object, "speed_f32", float_bits(shot.speed));
  value("state", object, "travelled_f32", float_bits(shot.travelled));
  value("state", object, "age_f32", float_bits(shot.age));
  value("state", object, "homing_f32", float_bits(shot.homing_time));
  value("state", object, "health_f32", float_bits(shot.health));
  value("state", object, "damage_scale_f32", float_bits(shot.damage_scale));
  value("state", object, "state_i32", static_cast<uint32_t>(shot.state));
  value("state", object, "static_next_i32", static_cast<uint32_t>(shot.static_next));
  value("state", object, "is_locked_u32", shot.target_at ? 1 : 0);
}

void FiringRange::observe() {
  if (is_candidate()) {
    driver_->read_all();
    if (fault_ != Fault::kRadarReadUnreported) driver_->read_radar();
  }
  value("state", "time", "sample_u32", sample_);
  for (const zwep::WeaponDef& def : zwep::state().defs) {
    if (def.flags & zwep::kBeam) {
      for (const zwep::Beam* beam = def.beams; beam; beam = beam->next) {
        value("state", "beam", "length_f32", float_bits(beam->length));
        value("state", "beam", "timer_f32", float_bits(beam->timer));
        value("state", "beam", "age_f32", float_bits(beam->age));
      }
      continue;
    }
    for (const zwep::Projectile* shot = def.active; shot; shot = shot->next) {
      value("state", "active", "weapon_u32", static_cast<uint32_t>(def.index));
      value("state", "active", "shot_u32", shot_id(shot));
      record_shot(*shot);
    }
  }
  for (const zwep::Projectile* shot = zwep::state().free_list; shot; shot = shot->next)
    value("state", "free", "shot_u32", shot_id(shot));
  for (const mech3::RadarBlip* blip : mech3::radar_blips()) {
    value("state", "radar", "shot_u32", shot_id(blip->shot));
    value("state", "radar", "hostile_u32", blip->hostile ? 1 : 0);
  }
  const zwep::HitState& hit = zwep::hit_state();
  vector("state", "hit", "from", hit.shot_from);
  vector("state", "hit", "to", hit.shot_to);
  value("state", "hit", "attacker_u32", node_id(hit.attacker));
  value("state", "hit", "killed_u32", node_id(hit.killed));
  value("state", "hit", "health_after_f32", float_bits(hit.health_after));
  value("state", "random", "state_u32", crt::msvc_rand_state());
  ++observation_;
}

// What it took, which is meant to differ between the roles.
void FiringRange::record_work() {
  const physics_shots::WorkCounts shots = driver_ ? driver_->counts() : physics_shots::WorkCounts{};
  const physics_scheduler::WorkCounts& queue = scheduler_.counts();
  observation_ -= 1;  // with the last observation
  value("work", "queries", "count_u32", segment_queries_);
  value("work", "weapons", "visits_u32", shots.visits);
  value("work", "weapons", "updates_u32", shots.shot_updates);
  value("work", "weapons", "steps_u32", shots.skipped_steps);
  value("work", "weapons", "rounds_u32", shots.jump_rounds);
  value("work", "queue", "inserts_u32", queue.queue_inserts);
  value("work", "queue", "erases_u32", queue.queue_erases);
}

}  // namespace physics_firing_range
