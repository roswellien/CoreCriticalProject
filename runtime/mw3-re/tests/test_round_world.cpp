#include "server/round_world.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/mech.h"
#include "mech3/mech_build.h"
#include "mech3/mech_control.h"
#include "mech3/mission_launch.h"
#include "mech3/turret.h"
#include "mech3/veh_basic_object.h"
#include "mech3/zainet_region.h"
#include "server/preflight.h"
#include "server/round_world_mech.h"

namespace {

// Compare hook identities without calling a callback after its engine has gone.
struct WorldHooks {
  WorldHooks() {
    mech3::set_veh_basic_hooks(nullptr);
    mech3::tur::set_turret_hooks(nullptr);
    vehicles = &mech3::veh_basic_hooks();
    turrets = &mech3::tur::turret_hooks();
  }

  void check(bool loaded) const {
    EXPECT((zsnd::state().queue != nullptr) == loaded);
    EXPECT((zsnd::hooks().output != nullptr) == loaded);
    EXPECT((zsnd::state().initialized != 0) == loaded);
    if (!loaded) EXPECT(!zrdr::state().archives_created);
    EXPECT((&mech3::veh_basic_hooks() != vehicles) == loaded);
    EXPECT((&mech3::tur::turret_hooks() != turrets) == loaded);
  }

  mech3::VehBasicHooks* vehicles;
  mech3::tur::TurretHooks* turrets;
};

struct MountGuard {
  zutl::Mounts saved = zutl::mounts();
  ~MountGuard() { zutl::mounts() = saved; }
};

bool have_local_mw3() {
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(MW3_GAME_DIR) / "Mech3Msg.dll",
                                          ec);
}

std::filesystem::path make_scratch_dir(const char* name) {
  const std::filesystem::path dir = std::filesystem::path(MW3_TEST_TMP) / name;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  return dir;
}

float distance_sq(const std::array<float, 3>& a, const std::array<float, 3>& b) {
  const float dx = a[0] - b[0];
  const float dy = a[1] - b[1];
  const float dz = a[2] - b[2];
  return dx * dx + dy * dy + dz * dz;
}

}  // namespace

TEST(round_world_rejects_invalid_roster_and_paths) {
  MountGuard guard;
  zutl::mounts() = zutl::Mounts{};
  const std::filesystem::path fake_game = make_scratch_dir("rw_fake_game");
  const std::filesystem::path scratch = make_scratch_dir("rw_invalid_scratch");

  mw3server::RoundWorld world;

  mw3server::RoundWorldConfig empty_roster;
  empty_roster.game_dir = fake_game;
  empty_roster.scratch_dir = scratch;
  EXPECT(world.load(empty_roster) == mw3server::WorldResult::kInvalidRoster);
  EXPECT(!world.is_loaded());

  mw3server::RoundWorldConfig only_empty_places = empty_roster;
  only_empty_places.pilot_ids = {0, 0, 0};
  EXPECT(world.load(only_empty_places) == mw3server::WorldResult::kInvalidRoster);

  mw3server::RoundWorldConfig too_many_pilots = empty_roster;
  for (uint32_t id = 1; id <= znet::kDedicatedPlaces + 1; ++id) {
    too_many_pilots.pilot_ids.push_back(id);
  }
  EXPECT(world.load(too_many_pilots) == mw3server::WorldResult::kInvalidRoster);

  mw3server::RoundWorldConfig duplicate_pilots = empty_roster;
  duplicate_pilots.pilot_ids = {42, 42};
  EXPECT(world.load(duplicate_pilots) == mw3server::WorldResult::kInvalidRoster);

  mw3server::RoundWorldConfig missing_game_dir;
  missing_game_dir.game_dir = fake_game / "does_not_exist";
  missing_game_dir.scratch_dir = scratch;
  missing_game_dir.pilot_ids = {10, 20};
  EXPECT(world.load(missing_game_dir) == mw3server::WorldResult::kInvalidGameDir);

  mw3server::RoundWorldConfig scratch_same_as_game;
  scratch_same_as_game.game_dir = fake_game;
  scratch_same_as_game.scratch_dir = fake_game;
  scratch_same_as_game.pilot_ids = {10, 20};
  EXPECT(world.load(scratch_same_as_game) == mw3server::WorldResult::kInvalidScratchDir);

  mw3server::RoundWorldConfig game_in_scratch = scratch_same_as_game;
  game_in_scratch.scratch_dir = fake_game.parent_path();
  EXPECT(world.load(game_in_scratch) == mw3server::WorldResult::kInvalidScratchDir);
  EXPECT(!world.is_loaded());

  mw3server::RoundWorldConfig scratch_in_fake_game;
  scratch_in_fake_game.game_dir = fake_game;
  scratch_in_fake_game.scratch_dir = fake_game / "nested_scratch";
  scratch_in_fake_game.pilot_ids = {10, 20};
  EXPECT(world.load(scratch_in_fake_game) == mw3server::WorldResult::kInvalidScratchDir);
  {
    std::error_code ec;
    EXPECT(!std::filesystem::exists(fake_game / "nested_scratch", ec));
  }

#if defined(_WIN32)
  {
    std::string upper_game = fake_game.u8string();
    for (char& ch : upper_game) {
      if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    mw3server::RoundWorldConfig scratch_case_alias;
    scratch_case_alias.game_dir = fake_game;
    scratch_case_alias.scratch_dir = std::filesystem::u8path(upper_game) / "nested_case_scratch";
    scratch_case_alias.pilot_ids = {10, 20};
    EXPECT(world.load(scratch_case_alias) == mw3server::WorldResult::kInvalidScratchDir);
    std::error_code ec;
    EXPECT(!std::filesystem::exists(fake_game / "nested_case_scratch", ec));
  }
#endif

  if (have_local_mw3()) {
    mw3server::RoundWorldConfig scratch_in_game;
    scratch_in_game.game_dir = MW3_GAME_DIR;
    scratch_in_game.scratch_dir = std::filesystem::path(MW3_GAME_DIR) / "nested_scratch";
    scratch_in_game.pilot_ids = {10, 20};
    EXPECT(world.load(scratch_in_game) == mw3server::WorldResult::kInvalidScratchDir);
  }

  EXPECT(mech3::mechs_alive() == 0);
  EXPECT(!zutl::exists("Mech3Msg.dll"));
}

TEST(round_world_fails_closed_on_missing_content) {
  MountGuard guard;
  zutl::mounts() = zutl::Mounts{};
  const std::filesystem::path empty_game = make_scratch_dir("rw_missing_content_game");
  const std::filesystem::path scratch = make_scratch_dir("rw_missing_content_scratch");

  mw3server::RoundWorld world;
  mw3server::RoundWorldConfig config;
  config.game_dir = empty_game;
  config.scratch_dir = scratch;
  config.pilot_ids = {11, 22};

  const mw3server::WorldResult result = world.load(config);
  EXPECT(result == mw3server::WorldResult::kMissingContent);
  EXPECT(!world.is_loaded());
  EXPECT(world.pilots().empty());
  EXPECT(!world.last_error().empty());
  EXPECT(mech3::mechs_alive() == 0);
  EXPECT(!zutl::exists("Mech3Msg.dll"));

  // Missing and empty c1 reader files must also be rejected before engine init.
  auto write_bytes = [](const std::filesystem::path& path, const char* data, size_t size) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (size > 0) out.write(data, static_cast<std::streamsize>(size));
  };
  write_bytes(empty_game / "Mech3Msg.dll", "stub", 4);
  write_bytes(empty_game / "zbd" / "reader.zbd", "stub", 4);
  write_bytes(empty_game / "zbd" / "c1" / "reader.zbd", "stub", 4);

  EXPECT(world.load(config) == mw3server::WorldResult::kMissingContent);
  EXPECT(!world.is_loaded());

  write_bytes(empty_game / "zbd" / "c1" / "readermp1.zbd", "", 0);
  EXPECT(world.load(config) == mw3server::WorldResult::kMissingContent);
  EXPECT(!world.is_loaded());
  EXPECT(mech3::mechs_alive() == 0);
  EXPECT(!zutl::exists("Mech3Msg.dll"));
}

TEST(round_world_two_loads_and_unloads_same_process) {
  WorldHooks hooks;
  EXPECT(have_local_mw3());
  if (!have_local_mw3()) return;

  MountGuard guard;
  zutl::mounts() = zutl::Mounts{};
  EXPECT(!zutl::exists("Mech3Msg.dll"));

  const uint32_t rosters[2][2] = {{101, 202}, {303, 404}};
  const char* scratch_names[2] = {"rw_load_one", "rw_load_two"};

  for (int run = 0; run < 2; ++run) {
    mw3server::RoundWorld world;
    mw3server::RoundWorldConfig config;
    config.game_dir = MW3_GAME_DIR;
    config.scratch_dir = make_scratch_dir(scratch_names[run]);
    config.pilot_ids = {rosters[run][0], rosters[run][1]};

    const mw3server::WorldResult result = world.load(config);
    EXPECT(result == mw3server::WorldResult::kOk);
    hooks.check(true);
    EXPECT(world.is_loaded());
    EXPECT(world.pilots().size() == znet::kDedicatedPlaces);

    if (world.pilots().size() == znet::kDedicatedPlaces) {
      EXPECT(world.pilots()[2].pilot_id == 0 && world.pilots()[2].mech == nullptr);
      const mw3server::SpawnedPilot& first = world.pilots()[0];
      const mw3server::SpawnedPilot& second = world.pilots()[1];

      EXPECT(first.pilot_id == rosters[run][0]);
      EXPECT(second.pilot_id == rosters[run][1]);
      EXPECT(first.mech != nullptr && second.mech != nullptr);
      EXPECT(first.mech != second.mech);

      if (first.mech && second.mech) {
        EXPECT(first.mech->active && first.mech->collides && !first.mech->remote);
        EXPECT(second.mech->active && second.mech->collides && !second.mech->remote);
        EXPECT(first.mech->controls != nullptr && second.mech->controls != nullptr);
        EXPECT(first.mech->controls != second.mech->controls);
        EXPECT(dynamic_cast<mech3::AiControls*>(first.mech->controls) == nullptr);
        EXPECT(dynamic_cast<mech3::AiControls*>(second.mech->controls) == nullptr);
        EXPECT(dynamic_cast<mech3::PlayerControls*>(first.mech->controls) == nullptr);
        EXPECT(dynamic_cast<mech3::PlayerControls*>(second.mech->controls) == nullptr);

        // Verify stock FFA opponent team/allies/enemies masks on both mechs.
        EXPECT(first.mech->team == 1u);
        EXPECT(first.mech->allies == 1u);
        EXPECT(first.mech->enemies == ~1u);
        EXPECT(second.mech->team == 2u);
        EXPECT(second.mech->allies == 2u);
        EXPECT(second.mech->enemies == ~2u);
        EXPECT((first.mech->enemies & second.mech->team) != 0u);
        EXPECT((second.mech->enemies & first.mech->team) != 0u);
        EXPECT((first.mech->allies & second.mech->team) == 0u);
        EXPECT((second.mech->allies & first.mech->team) == 0u);
      }

      EXPECT(distance_sq(first.spawn_position, second.spawn_position) > 1.0f);
      EXPECT(mech3::world().mission_player == nullptr);
      EXPECT(mech3::world().player == nullptr);
      EXPECT(mech3::launched_mech() == nullptr);
      EXPECT(mech3::mechs_alive() == 2);
      EXPECT(zutl::exists("Mech3Msg.dll"));

      std::printf(
          "  round_world run %d: pilot %u at (%.2f, %.2f, %.2f) yaw=%.2f; "
          "pilot %u at (%.2f, %.2f, %.2f) yaw=%.2f\n",
          run, static_cast<unsigned>(first.pilot_id), first.spawn_position[0],
          first.spawn_position[1], first.spawn_position[2], first.spawn_yaw,
          static_cast<unsigned>(second.pilot_id), second.spawn_position[0],
          second.spawn_position[1], second.spawn_position[2], second.spawn_yaw);
    }

    world.unload();
    EXPECT(!world.is_loaded());
    EXPECT(world.pilots().empty());
    hooks.check(false);
    EXPECT(mech3::mechs_alive() == 0);
    EXPECT(!zutl::exists("Mech3Msg.dll"));
  }
}

TEST(round_world_failure_after_first_spawn_cleans_up) {
  WorldHooks hooks;
  EXPECT(have_local_mw3());
  if (!have_local_mw3()) return;

  MountGuard guard;
  zutl::mounts() = zutl::Mounts{};
  EXPECT(!zutl::exists("Mech3Msg.dll"));

  bool hook_called = false;
  int32_t mechs_at_hook = -1;

  mw3server::RoundWorld world;
  mw3server::RoundWorldConfig config;
  config.game_dir = MW3_GAME_DIR;
  config.scratch_dir = make_scratch_dir("rw_fail_after_first_spawn");
  config.pilot_ids = {501, 502};
  config.after_first_spawn_hook = [&] {
    hooks.check(true);
    hook_called = true;
    mechs_at_hook = mech3::mechs_alive();
    return false;
  };

  const mw3server::WorldResult result = world.load(config);
  EXPECT(result == mw3server::WorldResult::kMechSpawnFailed);
  EXPECT(hook_called);
  EXPECT(mechs_at_hook == 1);
  EXPECT(!world.is_loaded());
  EXPECT(world.pilots().empty());
  hooks.check(false);
  EXPECT(mech3::mechs_alive() == 0);
  EXPECT(!zutl::exists("Mech3Msg.dll"));
}

namespace {

using WorldControls = std::array<znet::DedicatedControls, znet::kDedicatedPlaces>;

znet::DedicatedControls drive(float throttle, float turn) {
  znet::DedicatedControls controls;
  controls.throttle = znet::DedicatedControls::axis_from(throttle);
  controls.turn = znet::DedicatedControls::axis_from(turn);
  return controls;
}

// Both mechs walk, turn, twist, reverse and stop for 40 seconds of game time.
// The world's state after every step, as bytes, so that equal means identical.
std::vector<uint8_t> record_scripted_drive(mw3server::RoundWorld* world) {
  znet::WireWriter recording;
  for (int i = 0; i < 1200; ++i) {
    WorldControls controls;
    if (i >= 30) controls = {drive(1.0f, 0.0f), drive(1.0f, 0.0f)};
    if (i >= 200 && i < 320) controls[0] = drive(1.0f, 0.5f);
    if (i >= 320) controls[0].twist = znet::DedicatedControls::torso_from(0.5f);
    if (i >= 700) controls[1] = drive(-1.0f, 0.0f);
    if (i >= 1000) controls = {};
    world->step(controls);
    znet::write_world_state(&recording, world->state());
  }
  return recording.b;
}

}  // namespace

TEST(round_world_steps_the_same_way_every_time) {
  if (!have_local_mw3()) return;
  std::vector<uint8_t> recordings[2];
  for (std::vector<uint8_t>& recording : recordings) {
    mw3server::RoundWorld world;
    mw3server::RoundWorldConfig config;
    config.game_dir = MW3_GAME_DIR;
    config.scratch_dir = make_scratch_dir("rw_steps");
    config.pilot_ids = {1, 2};
    EXPECT(world.load(config) == mw3server::WorldResult::kOk);
    if (!world.is_loaded()) return;
    recording = record_scripted_drive(&world);
    EXPECT(world.state().step == 1200);
    world.unload();
  }
  EXPECT(recordings[0] == recordings[1]);
}

TEST(round_world_mechs_obey_their_controls) {
  if (!have_local_mw3()) return;
  mw3server::RoundWorld world;
  mw3server::RoundWorldConfig config;
  config.game_dir = MW3_GAME_DIR;
  config.scratch_dir = make_scratch_dir("rw_obey");
  config.pilot_ids = {1, 2};
  EXPECT(world.load(config) == mw3server::WorldResult::kOk);
  if (!world.is_loaded()) return;
  const auto run = [&](int steps, const WorldControls& controls) {
    for (int i = 0; i < steps; ++i) world.step(controls);
    return world.state();
  };

  const znet::DedicatedWorldState at_start = run(60, WorldControls{});  // settled on the ground
  const znet::DedicatedWorldState after_walk = run(150, WorldControls{drive(1.0f, 0.0f), znet::DedicatedControls{}});
  EXPECT(distance_sq(after_walk.mechs[0].position, at_start.mechs[0].position) > 100.0f);
  EXPECT(distance_sq(after_walk.mechs[1].position, at_start.mechs[1].position) < 0.01f);
  EXPECT(after_walk.mechs[0].throttle > 0.5f);

  const znet::DedicatedWorldState stopped = run(300, WorldControls{});
  const znet::DedicatedWorldState later = run(30, WorldControls{});
  EXPECT(distance_sq(stopped.mechs[0].position, later.mechs[0].position) < 0.01f);

  const znet::DedicatedWorldState turned = run(60, WorldControls{znet::DedicatedControls{}, drive(0.0f, 1.0f)});
  EXPECT(std::abs(turned.mechs[1].facing_y - later.mechs[1].facing_y) > 0.05f);

  WorldControls crouch;
  crouch[0].is_crouched = true;
  EXPECT(run(60, crouch).mechs[0].is_crouched);
  EXPECT(!run(60, WorldControls{}).mechs[0].is_crouched);

  WorldControls look;
  look[0].twist = znet::DedicatedControls::torso_from(1.0f);
  const float yaw_after_1s = std::abs(run(30, look).mechs[0].torso_yaw);
  EXPECT(yaw_after_1s > 0.05f);
  look[0].twist = 0;
  EXPECT(std::abs(run(30, look).mechs[0].torso_yaw) == yaw_after_1s);  // a speed: it stays
  look[0].torso_is_absolute = true;
  EXPECT(std::abs(run(150, look).mechs[0].torso_yaw) < 0.01f);  // a position: it returns

  world.set_pilot(1, 9);
  EXPECT(world.state().mechs[0].pilot_id == 1 && world.state().mechs[1].pilot_id == 9);
  world.unload();
}

// Each pilot's own game keeps its mech at least 9 m from others, as the original
// does. A server that let them closer would pull the two mechs into each other.
TEST(round_world_mechs_bump_into_each_other) {
  if (!have_local_mw3()) return;
  mw3server::RoundWorld world;
  mw3server::RoundWorldConfig config;
  config.game_dir = MW3_GAME_DIR;
  config.scratch_dir = make_scratch_dir("rw_bump");
  config.pilot_ids = {1, 2};
  EXPECT(world.load(config) == mw3server::WorldResult::kOk);
  if (!world.is_loaded()) return;

  // They start side by side, turn towards each other and walk until they meet.
  float nearest = 1e9f;
  float largest_step = 0;
  znet::DedicatedWorldState last = world.state();
  for (int step = 0; step < 1300; ++step) {
    const float turn = step >= 60 && step < 120 ? 1.0f : 0.0f;
    world.step({drive(1.0f, -turn), drive(1.0f, turn)});
    const znet::DedicatedWorldState now = world.state();
    nearest = std::min(nearest, distance_sq(now.mechs[0].position, now.mechs[1].position));
    for (size_t i = 0; i < 2; ++i) {
      largest_step = std::max(largest_step, distance_sq(now.mechs[i].position, last.mechs[i].position));
    }
    last = now;
  }
  nearest = std::sqrt(nearest);
  largest_step = std::sqrt(largest_step);
  std::printf("  nearest %.2f m, largest step %.2f m\n", nearest, largest_step);
  EXPECT(nearest < 12.0f);  // they did meet
  EXPECT(nearest > 6.0f);
  EXPECT(largest_step < 3.0f);
}

namespace {

using Point = std::array<float, 3>;

std::vector<Point> corners_of(const mech3::ai::EdgeNet& loop) {
  std::vector<Point> corners;
  for (size_t i = 0; i < loop.elems.size(); ++i) {
    const float* const at = loop.edge(static_cast<int32_t>(i))->point;
    corners.push_back({at[0], at[1], at[2]});
  }
  return corners;
}

float square_km_of(const std::vector<Point>& corners) {
  double twice_the_area = 0;
  for (size_t i = 0; i < corners.size(); ++i) {
    const Point& a = corners[i];
    const Point& b = corners[(i + 1) % corners.size()];
    twice_the_area += static_cast<double>(a[0]) * b[2] - static_cast<double>(b[0]) * a[2];
  }
  constexpr double kSquareMetersPerKm2 = 1.0e6;
  return static_cast<float>(std::abs(twice_the_area) / 2 / kSquareMetersPerKm2);
}

// Moves the mech this far to the inner side of the middle of the boundary's first side
// (or to the outer one, if negative), lets a step pass and says whether it still lives.
bool survives_at(mw3server::RoundWorld* world, const mech3::ai::EdgeNet& boundary, float inwards) {
  const std::vector<Point> corners = corners_of(boundary);
  const float* const normal = boundary.edge(0)->normal;
  Point at = {};
  for (size_t i = 0; i < at.size(); ++i) {
    at[i] = (corners[0][i] + corners[1][i]) / 2 + normal[i] * inwards;
  }
  mech3::Mech& mech = *world->pilots()[0].mech;
  mech.set_place(at.data(), 0);
  mech.collider.place(mech.transform);
  world->step({});
  return world->state().mechs[0].destroyed_by == znet::kNoPlace;
}

void check_map(const mech3::DedicatedMap& map) {
  mw3server::RoundWorld world;
  mw3server::RoundWorldConfig config;
  config.map = &map;
  config.game_dir = MW3_GAME_DIR;
  config.scratch_dir = make_scratch_dir("rw_map");
  config.pilot_ids = {1, 2};
  EXPECT(world.load(config) == mw3server::WorldResult::kOk);
  if (!world.is_loaded()) {
    std::printf("  %s: %s\n", map.map.id, world.last_error().c_str());
    return;
  }
  mech3::ai::Region* const warning = mech3::ai::region_find(map.warning_region);
  mech3::ai::Region* const outer = mech3::ai::region_find(map.outer_region);
  EXPECT(warning != nullptr && outer != nullptr);
  if (warning == nullptr || outer == nullptr) return;

  const float km2 = square_km_of(corners_of(*warning));
  std::printf("  %s: %.2f km2, %s\n", map.map.id, km2, mech3::map_size_of(km2).name);
  EXPECT(std::abs(km2 - map.km2) < 0.01f);
  for (const Point& corner : corners_of(*warning)) EXPECT(outer->inside(corner.data()));
  for (int i = 0; i < 16; ++i) {
    const std::string name = "remote_" + std::to_string(i);
    Point at = {};
    float yaw = 0;
    EXPECT(mw3server::detail::read_stock_spawn_point(name.c_str(), at.data(), &yaw));
    EXPECT(warning->inside(at.data()));
  }
  EXPECT(survives_at(&world, *outer, 5));
  EXPECT(!survives_at(&world, *outer, -5));
}

}  // namespace

TEST(round_world_every_map_has_its_size_its_starts_and_its_boundary) {
  if (!have_local_mw3()) return;
  // The game's folder may be a link here, which has_map_files() refuses.
  const std::string game_dir = std::filesystem::canonical(MW3_GAME_DIR).u8string();
  int checked = 0;
  for (const mech3::DedicatedMap& map : mech3::kDedicatedMaps) {
    if (!mw3server::has_map_files(game_dir, map.map)) {
      std::printf("  %s: skipped, its files are not there\n", map.map.id);
      continue;
    }
    check_map(map);
    ++checked;
  }
  EXPECT(checked > 0);
}
