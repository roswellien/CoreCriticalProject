#include "physics_shots_pair.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <map>
#include <optional>

#include "check.h"
#include "gamez/zutil/zfix.h"

namespace physics_shots_pair {
namespace {

using namespace physics_firing_range;
using zwep::Vec3f3;

constexpr Vec3f3 kMuzzle{0, 50, 0};
constexpr Vec3f3 kAhead{1, 0, 0};
// Missiles start slowly: an LRM is n * (n + 1) / 30 m away after n samples, an SRM
// two thirds of that. An AC shell makes 13.3 m a sample, a PPC shot 30 m.

constexpr int kFirstList = 1;  // before the mechs
constexpr int kMechList = 2;   // mechs and turrets; the weapons are list 3
constexpr int kAfterWeapons = 4;

struct Scenario {
  uint32_t samples = 0;
  size_t pool_size = 16;
  size_t extra_weapons = 0;
  std::function<void(FiringRange& range)> set_up;
  bool has_artemis_fix = true;
  bool records_work = false;
};

Vec3f3 unit(float x, float y, float z) {
  const float length = std::sqrt((x * x + y * y) + z * z);
  return {x / length, y / length, z / length};
}
Vec3f3 beside(float z) { return {0, 50, z}; }

FireOptions locked_on(Target& target) {
  FireOptions options;
  options.target = &target;
  return options;
}

// --- Straight shots ---

// To the end of the range, to a wall, past walls the original's sort leaves out
// of order, and past a wall that moves while the shot is on its way.
void straight_shots(FiringRange& range) {
  Panel& near_wall = range.add_wall(200);
  Panel& far_wall = range.add_wall(300);
  Panel& first_wall = range.add_wall(95);  // the sort leaves it behind the 200 one
  for (Panel* panel : {&near_wall, &far_wall, &first_wall}) panel->low[2] = 20;
  Panel& moving_wall = range.add_wall(150);
  moving_wall.high[2] = -20;
  range.at(1, kMechList, [&range] {
    range.fire(kAc10, beside(0), kAhead);  // between the walls, to its range
    range.fire(kPpc, beside(50), kAhead);
    range.fire(kMachineGun, beside(60), kAhead);  // the 95 wall
    range.fire(kAc10, beside(-50), kAhead);
    FireOptions running;
    running.shooter_velocity = {-20, 0, 7};
    range.fire(kPpc, beside(-60), kAhead, running);
  });
  range.at(5, kMechList, [&range, &moving_wall] { range.move_panel(moving_wall, 0, 260); });
  range.observe_at({1, 4, 7, 20, 36});
}

void water_crossings(FiringRange& range) {
  Panel& shallow = range.add_floor(0, 40, 120);
  shallow.surface = Surface::kWater;
  Panel& deep = range.add_floor(0, 121, 400);
  deep.surface = Surface::kWater;
  range.add_floor(-2, 40, 120);  // reached in the same sample as the water
  range.add_floor(-62, 121, 400);
  range.at(1, kMechList, [&range] {
    range.fire(kAc10, {0, 60, 0}, unit(4, -3, 0));
    range.fire(kAc10, {100, 60, 5}, unit(4, -3, 0));
    range.fire(kLrm, {0, 60, 10}, unit(4, -3, 0));
    range.fire(kLrm, {110, 60, 15}, unit(4, -3, 0));
    range.fire(kSrm, {110, 60, 25}, unit(4, -3, 0));
  });
  range.observe_at({6, 12, 40, 60});
}

// A mech in the way at the last moment, and out of it; one that was parked
// there after moving; a wall switched on and one deleted; the camera's zone.
void obstacles(FiringRange& range) {
  const auto wall_at = [&range](float x, float from_z) -> Panel& {
    Panel& wall = range.add_wall(x);
    wall.low[1] = 40, wall.high[1] = 60;  // small: far shots need not hear of it
    wall.low[2] = from_z, wall.high[2] = from_z + 10;
    return wall;
  };
  Panel& parked = wall_at(180, -5);
  Panel& arriving = wall_at(500, 15);
  arriving.takes_damage = arriving.dies_when_hit = true;
  Panel& hidden = wall_at(120, 35);
  hidden.is_active = false;
  Panel& deleted = wall_at(130, 55);
  Panel& other_zone = wall_at(90, 75);
  other_zone.zone = 2;
  Panel& leaving = wall_at(128, 95);
  Panel& stepping_aside = wall_at(128, 115);
  range.at(1, kMechList, [&range, &parked] { range.move_panel(parked, 0, 170); });
  // The missiles and the shells pass 120 to 133 m in the same samples.
  range.at(4, kMechList, [&range] {
    for (const float z : {0.0f, 20.0f, 40.0f, 60.0f, 80.0f, 100.0f})
      range.fire(kLrm, beside(z), kAhead);
    FireOptions own_zone;
    own_zone.zone = 1;  // never sees the zone 2 wall
    range.fire(kLrm, beside(82), kAhead, own_zone);
  });
  range.at(54, kMechList, [&range] {
    for (const float z : {1.0f, 21.0f, 41.0f, 61.0f, 81.0f, 101.0f, 121.0f})
      range.fire(kAc10, beside(z), kAhead);
  });
  range.at(50, kFirstList, [&range] { range.set_camera_zone(2); });
  range.at(58, kFirstList, [&range] { range.set_camera_zone(1); });
  // Two samples before the shell would have hit it there.
  range.at(61, kMechList, [&range, &leaving] { range.move_panel(leaving, 0, 400); });
  range.at(62, kMechList, [&range, &hidden] { range.switch_panel(hidden, true); });
  range.at(63, kMechList, [&range, &arriving] { range.move_panel(arriving, 0, 128); });
  // In the very sample of the hit.
  range.at(63, kMechList, [&range, &stepping_aside] { range.move_panel(stepping_aside, 0, 420); });
  range.at(63, kAfterWeapons, [&range, &deleted] { range.switch_panel(deleted, false); });
  range.at(66, kMechList, [&range, &arriving] { range.move_panel(arriving, 0, 450); });
  range.observe_at({9, 53, 57, 62, 63, 65, 80, 110});
}

void obstacles_with_frames_counted(FiringRange& range) {
  range.count_frames();
  obstacles(range);
}

// The PPC goes before the AC in a sample. What it hits moves into the AC shot's
// way, then away from it; and the AC's hit moves a plate a PPC shot has passed.
void one_hit_moves_the_next(FiringRange& range) {
  Panel& switch_plate = range.add_wall(265);  // the PPC gets there in its 9th sample
  switch_plate.low[2] = -5, switch_plate.high[2] = 5;
  Panel& plate = range.add_wall(1000);
  plate.low[2] = 15, plate.high[2] = 25;
  switch_plate.takes_damage = plate.takes_damage = true;
  switch_plate.draws_when_hit = plate.draws_when_hit = true;
  switch_plate.when_hit = [&range, &plate] { range.move_panel(plate, 0, 118); };
  plate.when_hit = [&range, &plate, &switch_plate] {
    range.move_panel(plate, 0, 900);
    range.move_panel(switch_plate, 0, 290);  // ahead of the second PPC shot
    range.move_panel(switch_plate, 2, 30);
  };
  range.at(1, kMechList, [&range] {
    range.fire(kPpc, beside(0), kAhead);
    range.fire(kPpc, beside(37), kAhead);
    range.fire(kAc10, beside(20), kAhead);  // 106.7 to 120 in its 9th sample
    range.fire(kAc10, beside(22), kAhead);
    range.fire(kSrm, beside(100), kAhead);
  });
  range.observe_at({8, 9, 10, 25, 40});
}

void pellet_burst(FiringRange& range) {
  Panel& wall = range.add_wall(150);
  wall.takes_damage = wall.draws_when_hit = true;
  range.at(1, kMechList, [&range] {
    range.fire(kLbx, beside(0), kAhead);
    range.fire(kSrm, beside(90), kAhead);
  });
  range.at(2, kMechList, [&range] { range.fire(kLbx, beside(-40), unit(5, 1, 0)); });
  range.observe_at({2, 3, 4, 5, 12, 40});
}

// --- Missiles ---

void long_missiles(FiringRange& range) {
  Panel& wall = range.add_wall(450);
  wall.takes_damage = true;
  wall.low[2] = -10, wall.high[2] = 35;
  Panel& close = range.add_wall(60);  // inside RANGE_MINIMUM
  close.low[2] = 95, close.high[2] = 105;
  Target& still = range.add_target({300, 80, 70});
  Panel& still_body = range.add_wall(300);
  still_body.takes_damage = true;
  still_body.low = {300, 70, 60};
  still_body.high = {300, 90, 80};
  Target& runner = range.add_target({200, 50, -60});
  Target& late = range.add_target({250, 20, -90});
  Target& lost = range.add_target({200, 90, 60});
  range.at(1, kMechList, [&] {
    range.fire(kLrm, beside(0), kAhead);
    range.fire(kLrm, beside(50), kAhead, locked_on(still));
    range.fire(kLrm, beside(-20), kAhead, locked_on(runner));
    range.fire(kLrm, beside(-40), kAhead, locked_on(late));
    range.fire(kNarc, beside(30), kAhead, locked_on(lost));
    range.fire(kLrm, beside(100), kAhead);
    FireOptions running = locked_on(still);
    running.shooter_velocity = {15, 0, 9};
    range.fire(kLrm, beside(60), kAhead, running);
  });
  for (uint32_t sample = 1; sample <= 90; ++sample)
    range.at(sample, kMechList, [&range, &runner, sample] {
      range.move_target(runner, {200 - 0.7f * sample, 50, -60 + 0.9f * sample});
    });
  range.at(60, kMechList, [&range, &late] { range.move_target(late, {250, 20, 40}); });
  range.at(45, kMechList, [&range, &lost] { range.drop_lock(lost); });
  // None right before the lock is dropped or the late target moves: it would catch
  // the missiles up in passing.
  range.observe_at({3, 47, 62, 90, 130, 180});
}

std::optional<float> stepped_ground(const Vec3f3& at) {
  if (at.x < 100) return 0.0f;
  if (at.x < 250) return 44.0f;                                    // under 10 m below the missiles
  return at.x < 450 ? std::optional<float>(20.0f) : std::nullopt;  // the map ends
}

void ground_following(FiringRange& range) {
  range.set_ground(stepped_ground);
  Panel& barrier = range.add_wall(900);
  barrier.low[2] = -30, barrier.high[2] = 30;
  Target& target = range.add_target({1000, 45, 0});
  Target& aside = range.add_target({400, 60, -400});  // still turning to it later
  range.at(1, kMechList, [&range, &target, &aside] {
    FireOptions fcs = locked_on(target);
    fcs.has_fcs = true;
    range.fire(kLrm, beside(0), kAhead, fcs);
    range.fire(kSrm, beside(10), kAhead, fcs);
    range.fire(kLrm, beside(-10), kAhead, locked_on(aside));
  });
  // The pool is empty: this shot is dropped and its FCS setting left for the next
  // one, which the original's homing reads (the Artemis fix off).
  range.at(40, kMechList, [&range, &target] {
    FireOptions fcs = locked_on(target);
    fcs.has_fcs = true;
    range.fire(kLrm, beside(-15), kAhead, fcs);
  });
  // Nowhere near a missile, but across their line to the target.
  range.at(60, kMechList, [&range, &barrier] { range.switch_panel(barrier, false); });
  range.at(66, kMechList, [&range, &barrier] { range.switch_panel(barrier, true); });
  range.at(70, kMechList, [&range] {
    range.change_ground([](const Vec3f3& at) { return stepped_ground({at.x - 60, at.y, at.z}); },
                        {250, 40, 0}, 200);
  });
  range.observe_at({20, 59, 65, 75, 110, 170});
}

// The missiles share the random numbers with a handler, a mech and two beams,
// one before and one after them in the weapon order.
void drifting_missiles(FiringRange& range) {
  Panel& wall = range.add_wall(200);  // the first salvo gets there near sample 94
  wall.takes_damage = wall.draws_when_hit = true;
  wall.low[2] = -30;
  Panel& pond = range.add_floor(0, -100, 0);
  pond.surface = Surface::kWater;
  Target& near_miss = range.add_target({100, 55, -60});
  range.at(1, kMechList, [&] {
    for (const float z : {0.0f, 2.0f, 4.0f}) range.fire(kSrm, beside(z), kAhead);
    range.fire(kSrm, beside(-60), kAhead, locked_on(near_miss));  // near it, no draws
    range.fire(kStreak, beside(-70), kAhead, locked_on(near_miss));
  });
  range.at(20, kMechList, [&range] {
    for (const float z : {10.0f, 12.0f}) range.fire(kSrm, beside(z), kAhead);
  });
  const auto draws_at = [&range](uint32_t sample, int list) {
    range.at(sample, list, [&range] { range.draw("mech"); });
  };
  draws_at(1, kFirstList);
  draws_at(17, kMechList);
  for (int i = 0; i < 2; ++i) draws_at(33, kAfterWeapons);
  for (const uint32_t sample : {93u, 94u, 95u, 96u}) {  // around the hits
    draws_at(sample, kMechList);
    draws_at(sample, kAfterWeapons);
  }
  range.at(60, kMechList, [&range] {
    const auto laser = range.start_beam(kLaser, {-50, 30, 0}, {0, -1, 0});
    const auto tag = range.start_beam(kTag, {-50, 30, 9}, {0, -1, 0});
    range.at(70, kMechList, [&range, laser, tag] {
      range.stop_beam(laser);
      range.stop_beam(tag);
    });
  });
  range.observe_at({5, 19, 33, 62, 69, 80, 94, 95, 150});
}

// An anti-missile system shoots from the radar; LRM_BG can be hit by anything.
void shot_down_missiles(FiringRange& range) {
  Panel& wall = range.add_wall(100);
  wall.takes_damage = true;
  range.at(1, kMechList, [&range] {
    FireOptions on_radar;
    on_radar.is_on_radar = true;
    range.fire(kLrm, beside(0), kAhead, on_radar);
    range.fire(kLrm, beside(30), kAhead, on_radar);
    range.fire(kSrm, beside(60), kAhead, on_radar);
    range.fire(kLrm, beside(-30), kAhead, on_radar);  // shot down far from any wall
  });
  range.at(30, kMechList, [&range] { range.shoot_down_nearest({0, 50, -60}); });
  // Not on the radar in its first sample, whose tick it missed. Out of reach.
  range.at(31, kAfterWeapons, [&range] {
    FireOptions on_radar;
    on_radar.is_on_radar = true;
    range.fire(kLrm, beside(-300), kAhead, on_radar);
  });
  // Sample 55 is where the LRMs reach the wall; in 56 and 67 the radar still lists
  // what ended the sample before.
  for (const uint32_t sample : {55u, 56u, 67u, 68u})
    range.at(sample, kMechList, [&range] { range.shoot_down_nearest({40, 50, 10}); });
  range.observe_at({10, 30, 31, 54, 55, 56, 66, 67, 80});
}

void shootable_missiles(FiringRange& range) {
  Panel& wall = range.add_wall(120);
  wall.low[2] = -20, wall.high[2] = 25;
  // Flies slowly at first: where it is when the others come is easy to aim at.
  range.at(1, kMechList, [&range] {
    range.fire(kBigLrm, {90, 50, 40}, {0, 0, 1});  // a shot crosses its path
    range.fire(kBigLrm, {60, 0, 10}, {0, 1, 0});   // comes up through a beam
    range.fire(kBigLrm, {0, 90, -90}, unit(1, 0, 1));
    // Two missiles head for each other and meet in sample 47.
    range.fire(kLrm, beside(-90), kAhead);
    range.fire(kBigLrm, {150, 50, -90}, {-1, 0, 0});
  });
  // One appears where a shell passes in the very sample.
  range.at(40, kMechList, [&range] { range.fire(kAc10, beside(-60), kAhead); });
  range.at(47, kMechList, [&range] { range.fire(kBigLrm, {100, 50, -60}, {0, 1, 0}); });
  // Beside the SRM's burst on the wall, in sample 61.
  range.at(20, kMechList, [&range] { range.fire(kSrm, {80, 50, 20}, {1, 0, 0}); });
  range.at(56, kMechList, [&range] { range.fire(kBigLrm, {125, 50, 30}, {0, 1, 0}); });
  range.at(22, kMechList, [&range] {
    for (int i = 0; i < 9; ++i) range.fire(kAc10, {0, 50, 48.0f + 2.0f * i}, kAhead);
  });
  range.at(2, kMechList, [&range] {
    const auto laser = range.start_beam(kLaser, {0, 20, 10}, kAhead);
    range.at(60, kMechList, [&range, laser] { range.stop_beam(laser); });
  });
  range.observe_at({19, 27, 28, 45, 61, 100});
}

// A mech in the missile's way fires. Its shot's hit moves something else while the
// mech is hidden from the queries, which must not make the way look free.
void shooter_in_the_way(FiringRange& range) {
  const auto plate_at = [&range](float x, float from_z) -> Panel& {
    Panel& plate = range.add_wall(x);
    plate.low[1] = 40, plate.high[1] = 60;
    plate.low[2] = from_z, plate.high[2] = from_z + 10;
    plate.takes_damage = true;
    return plate;
  };
  Panel& mech = plate_at(150, -5);
  Panel& bystander = plate_at(900, 40);
  Panel& target = plate_at(230, -5);
  target.when_hit = [&range, &bystander] { range.move_panel(bystander, 0, 100); };
  range.at(1, kMechList, [&range] { range.fire(kLrm, beside(0), kAhead); });
  range.at(60, kMechList, [&range, &mech] {
    FireOptions from_mech;
    from_mech.shooter = &mech;
    range.fire(kPpc, {150, 50, 0}, kAhead, from_mech);  // hits in sample 62
  });
  range.observe_at({62, 67, 80});  // the LRM reaches the mech in sample 67
}

// What a shell hits fires back at once: a shell of the same weapon and one of an
// earlier weapon, which fly from the next sample on, and a missile of a later one.
void return_fire(FiringRange& range) {
  Panel& turret = range.add_wall(100);
  turret.takes_damage = true;
  bool has_fired = false;
  turret.when_hit = [&range, has_fired]() mutable {
    if (has_fired) return;
    has_fired = true;
    for (const Weapon weapon : {kPpc, kAc10, kLrm, kSrm})
      range.fire(weapon, {99, 50, 0}, {-1, 0, 0});
  };
  range.at(1, kMechList, [&range] {
    range.fire(kAc10, beside(0), kAhead);
    range.fire(kAc10, beside(5), kAhead);
    range.fire(kSrm, beside(10), kAhead);
  });
  range.observe_at({7, 8, 9, 20, 60});
}

// --- The pool and the beams ---

void reused_slots(FiringRange& range) {
  Panel& wall = range.add_wall(100);
  wall.takes_damage = true;
  FireOptions on_radar;
  on_radar.is_on_radar = true;
  range.at(1, kMechList, [&range, on_radar] {
    range.fire(kAc10, beside(0), kAhead);
    range.fire(kLrm, beside(5), kAhead, on_radar);
    range.fire(kSrm, beside(-5), kAhead, on_radar);
    range.fire(kAc10, beside(9), kAhead);  // no slot left
  });
  // The AC shot ends in sample 8; its slot is taken again in the same sample.
  range.at(8, kAfterWeapons, [&range] { range.fire(kSrm, beside(20), kAhead); });
  range.at(30, kMechList, [&range] { range.kill_all(); });
  range.at(30, kMechList, [&range, on_radar] { range.fire(kLrm, beside(5), kAhead, on_radar); });
  range.at(31, kAfterWeapons, [&range] { range.kill_all(); });
  range.observe_at({7, 8, 9, 30, 31, 32});
}

// Two TAG strikes: the second moves the point the first one's missiles fly to.
// Far ones run out of range and burst in the air.
void air_strikes(FiringRange& range) {
  Panel& marked = range.add_wall(300);
  marked.takes_damage = true;
  range.at(1, kMechList, [&range] {
    const auto first = range.start_beam(kTag, beside(0), kAhead);
    range.at(40, kMechList, [&range, first] { range.stop_beam(first); });
  });
  range.at(90, kMechList, [&range] {
    const auto second = range.start_beam(kTag, beside(60), unit(6, 1, 1));
    range.at(130, kMechList, [&range, second] { range.stop_beam(second); });
  });
  range.at(135, kMechList, [&range, &marked] { range.switch_panel(marked, false); });
  range.observe_at({39, 89, 129, 180, 260, 420});
}

void beams_beside_shots(FiringRange& range) {
  Panel& wall = range.add_wall(190);
  wall.takes_damage = true;
  range.at(1, kMechList, [&range] {
    range.fire(kAc10, beside(3), kAhead);
    range.fire(kLrm, beside(6), kAhead);
  });
  range.at(3, kMechList, [&range] {
    const auto laser = range.start_beam(kLaser, beside(0), kAhead);
    range.at(20, kMechList, [&range, laser] { range.stop_beam(laser); });
  });
  range.at(6, kAfterWeapons, [&range] {
    const auto late = range.start_beam(kLaser, beside(1), kAhead);
    range.at(9, kAfterWeapons, [&range, late] { range.stop_beam(late); });
  });
  range.observe_at({2, 3, 10, 20, 21, 80});
}

// --- Work ---

Scenario work(uint32_t samples, std::function<void(FiringRange&)> set_up) {
  Scenario scenario;
  scenario.samples = samples;
  scenario.records_work = true;
  scenario.set_up = [samples, set_up](FiringRange& range) {
    set_up(range);
    range.observe_at({samples});
  };
  return scenario;
}

const std::map<std::string, Scenario>& scenarios() {
  static const std::map<std::string, Scenario> all = [] {
    std::map<std::string, Scenario> made;
    const auto add = [&made](const char* name, uint32_t samples, size_t pool_size,
                             std::function<void(FiringRange&)> set_up) -> Scenario& {
      Scenario& scenario = made[name];
      scenario.samples = samples;
      scenario.pool_size = pool_size;
      scenario.set_up = std::move(set_up);
      return scenario;
    };
    add("straight", 36, 8, straight_shots);
    add("water", 60, 8, water_crossings);
    add("obstacles", 110, 16, obstacles);
    add("obstacles_frames", 110, 16, obstacles_with_frames_counted);
    add("same_sample", 40, 8, one_hit_moves_the_next);
    add("pellets", 40, 16, pellet_burst);
    add("long_missiles", 180, 8, long_missiles);
    add("ground", 170, 3, ground_following);
    add("ground_no_artemis", 170, 3, ground_following).has_artemis_fix = false;
    add("drift", 150, 8, drifting_missiles);
    add("shot_down", 90, 4, shot_down_missiles);
    add("shootable", 100, 16, shootable_missiles);
    add("hidden_shooter", 80, 4, shooter_in_the_way);
    add("return_fire", 60, 8, return_fire);
    add("slots", 32, 3, reused_slots);
    add("air_strikes", 420, 16, air_strikes);
    add("beams", 80, 4, beams_beside_shots);
    for (const uint32_t samples : {30u, 300u, 3000u}) {
      const std::string span = std::to_string(samples);
      made["work_idle_" + span] = work(samples, [](FiringRange&) {});
      made["work_idle_" + span].extra_weapons = 1000;
      made["work_straight_" + span] = work(samples, [](FiringRange& range) {
        range.weapon(kAc10).range = 1e9f;
        range.at(1, kMechList, [&range] { range.fire(kAc10, kMuzzle, kAhead); });
      });
    }
    const std::pair<const char*, Weapon> missiles[] = {
        {"work_lrm", kLrm},   {"work_srm", kSrm},        {"work_streak", kStreak},
        {"work_narc", kNarc}, {"work_big_lrm", kBigLrm}, {"work_tag_missile", kTagMissile}};
    for (const auto& [name, weapon] : missiles)
      made[name] = work(300, [weapon = weapon](FiringRange& range) {
        range.at(1, kMechList, [&range, weapon] { range.fire(weapon, kMuzzle, kAhead); });
      });
    return made;
  }();
  return all;
}

std::vector<uint32_t> admissions(Admission admission, uint32_t samples) {
  if (admission == Admission::kAllAtOnce) return {samples};
  if (admission == Admission::kOneByOne) return std::vector<uint32_t>(samples, 1);
  std::vector<uint32_t> uneven;
  const uint32_t pattern[] = {2, 0, 1, 4, 0, 3, 1};
  uint32_t left = samples;
  for (size_t i = 0; left > 0; ++i) {
    const uint32_t next = std::min(left, pattern[i % std::size(pattern)]);
    uneven.push_back(next);
    left -= next;
  }
  return uneven;
}

}  // namespace

const std::vector<std::string>& scenario_names() {
  static const std::vector<std::string> names = [] {
    std::vector<std::string> made;
    for (const auto& [name, scenario] : scenarios()) made.push_back(name);
    return made;
  }();
  return names;
}

Outcome run_scenario(const std::string& name, Role role, Admission admission, const Record& record,
                     Fault fault) {
  Outcome outcome;
  const auto found = scenarios().find(name);
  if (found == scenarios().end()) return outcome;
  const Scenario& scenario = found->second;
  const bool saved_artemis_fix = zfix::options().artemis;
  zfix::options().artemis = scenario.has_artemis_fix;
  {
    FiringRange range(role, fault, record, scenario.pool_size, scenario.extra_weapons);
    scenario.set_up(range);
    range.run(admissions(admission, scenario.samples));
    if (scenario.records_work) range.record_work();
    outcome.is_known = true;
    outcome.samples = scenario.samples;
    outcome.segment_queries = range.segment_queries();
    outcome.scheduler_halt = range.scheduler().halt();
    outcome.queue = range.scheduler().counts();
    if (const physics_shots::ShotDriver* driver = range.driver()) {
      outcome.halt = driver->halt();
      outcome.work = driver->counts();
      if (driver->unsupported_weapon())
        outcome.unsupported_weapon = driver->unsupported_weapon()->key;
    }
  }
  zfix::options().artemis = saved_artemis_fix;
  return outcome;
}

bool run_paired(const std::string& scenario, bool is_candidate, const Record& record) {
  const std::pair<const char*, Admission> endings[] = {{"_one_v1", Admission::kAllAtOnce},
                                                       {"_split_v1", Admission::kOneByOne},
                                                       {"_uneven_v1", Admission::kIrregular}};
  const std::string prefix = "shots_";
  if (scenario.compare(0, prefix.size(), prefix) != 0) return false;
  for (const auto& [ending, admission] : endings) {
    const std::string suffix = ending;
    if (scenario.size() <= prefix.size() + suffix.size()) continue;
    const size_t name_end = scenario.size() - suffix.size();
    if (scenario.compare(name_end, suffix.size(), suffix) != 0) continue;
    const std::string name = scenario.substr(prefix.size(), name_end - prefix.size());
    const Outcome outcome =
        run_scenario(name, is_candidate ? Role::kCandidate : Role::kReference, admission, record);
    EXPECT(outcome.halt == physics_shots::Halt::kNone);
    EXPECT(outcome.scheduler_halt == physics_scheduler::Halt::kNone);
    return outcome.is_known;
  }
  return false;
}

}  // namespace physics_shots_pair
