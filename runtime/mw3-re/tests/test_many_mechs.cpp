// Worlds with more than two mechs, and with places that are empty for a while (#1151).
#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "check.h"
#include "mech3/app_mech.h"
#include "mech3/mech.h"
#include "mech3/weapon.h"
#include "server/round_rules.h"
#include "server/round_world.h"
#include "server/world_loop.h"
#include "server/world_protocol.h"

namespace {
using mw3server::RoundRules;
using mw3server::RoundWorld;
using znet::kDedicatedPlaces;
using znet::kNoPlace;
using Controls = std::array<znet::DedicatedControls, kDedicatedPlaces>;

constexpr int kStepsPerSecond = static_cast<int>(znet::kDedicatedStepsPerSecond);

// A round as the world's own process runs it.
struct Round {
  RoundWorld world;
  RoundRules rules{without_limits()};
  Controls controls;

  Round(const char* scratch_name, const std::vector<uint32_t>& pilot_ids) {
    const std::filesystem::path game = MW3_GAME_DIR;
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(game / "Mech3Msg.dll", ignored)) {
      std::printf("  skipped: no local game files\n");
      return;
    }
    mw3server::RoundWorldConfig config;
    config.game_dir = game;
    config.scratch_dir = std::filesystem::path(MW3_TEST_TMP) / scratch_name;
    config.pilot_ids = pilot_ids;
    EXPECT(world.load(config) == mw3server::WorldResult::kOk);
  }

  static znet::DedicatedRules without_limits() {
    znet::DedicatedRules rules;
    rules.kill_limit = znet::kDedicatedNoLimit;
    rules.minutes = znet::kDedicatedNoLimit;
    return rules;
  }

  void step() {
    world.step(controls);
    const znet::DedicatedWorldState state = world.state();
    std::array<RoundRules::MechFate, kDedicatedPlaces> fates;
    for (size_t place = 0; place < fates.size(); ++place) {
      fates[place] = {state.mechs[place].destroyed_by, world.is_wreck_at_rest(place)};
    }
    rules.finish_step(fates);
    for (size_t place = 0; place < fates.size(); ++place) {
      if (world.pilots()[place].pilot_id == 0 || !rules.may_respawn(place)) continue;
      EXPECT(world.respawn(place));
      rules.note_respawn(place);
    }
  }
  void run(int steps) {
    for (int i = 0; i < steps; ++i) step();
  }

  mech3::Mech& mech(size_t place) { return *world.pilots()[place].mech; }
  uint8_t destroyed_by(size_t place) const { return world.state().mechs[place].destroyed_by; }

  int standing_mechs() const {
    const znet::DedicatedWorldState state = world.state();
    const auto is_standing = [](const znet::DedicatedMechState& mech) {
      return mech.pilot_id != 0 && mech.destroyed_by == kNoPlace;
    };
    return static_cast<int>(std::count_if(state.mechs.begin(), state.mechs.end(), is_standing));
  }

  void put(size_t place, const std::array<float, 3>& at, float yaw) {
    mech(place).set_place(at.data(), yaw);
    mech(place).collider.place(mech(place).transform);
  }

  // Fires everything at the other place's mech until that is destroyed.
  bool destroy(size_t shooter, size_t target) {
    znet::DedicatedControls& wanted = controls[shooter];
    wanted.fire_mode = znet::FireMode::kGroup;
    wanted.selected_weapons = 0xffff;
    wanted.target_place = static_cast<uint8_t>(target);
    wanted.has_aim = true;
    constexpr int kLongestFight = 180 * kStepsPerSecond;
    for (int i = 0; i < kLongestFight && destroyed_by(target) == kNoPlace; ++i) {
      mech3::node_world_cached(mech(target).torso->node, wanted.aim.data());
      wanted.is_trigger_down = i % 10 < 5;
      mech(shooter).heat = 0;
      step();
    }
    wanted = znet::DedicatedControls{};
    return destroyed_by(target) != kNoPlace;
  }
};

bool open_pipe(std::array<int, 2>* ends) {
#if defined(_WIN32)
  return ::_pipe(ends->data(), mw3server::kWorldPipeBytes, _O_BINARY) == 0;
#else
  return ::pipe(ends->data()) == 0;
#endif
}

// As mw3server reads them, until the pipe is closed. There must be one at least.
bool reports_are_valid(int pipe) {
  std::vector<uint8_t> bytes;
  std::array<uint8_t, 4096> buffer;
  for (;;) {
    const auto bytes_read = ::read(pipe, buffer.data(), static_cast<unsigned>(buffer.size()));
    if (bytes_read <= 0) break;
    bytes.insert(bytes.end(), buffer.begin(), buffer.begin() + bytes_read);
  }
  size_t used = 0;
  while (bytes.size() - used >= mw3server::kWorldReportPrefixBytes) {
    size_t payload_bytes = 0;
    if (!mw3server::read_world_report_prefix(bytes.data() + used, &payload_bytes)) return false;
    used += mw3server::kWorldReportPrefixBytes;
    mw3server::WorldReport report;
    if (bytes.size() - used < payload_bytes) return false;
    if (!mw3server::decode_world_report_payload(bytes.data() + used, payload_bytes, &report)) {
      return false;
    }
    used += payload_bytes;
  }
  return used > 0 && used == bytes.size();
}

}  // namespace

TEST(many_mechs_stand_in_their_places_with_empty_ones_between) {
  std::vector<uint32_t> ids(kDedicatedPlaces, 0);
  ids[1] = 11;
  ids[2] = 22;
  ids[9] = 33;
  ids[15] = 44;
  Round round("many_gaps", ids);
  if (!round.world.is_loaded()) return;
  round.run(kStepsPerSecond);
  const znet::DedicatedWorldState state = round.world.state();
  EXPECT(round.standing_mechs() == 4);
  uint32_t teams = 0;
  for (size_t place = 0; place < kDedicatedPlaces; ++place) {
    const mw3server::SpawnedPilot& pilot = round.world.pilots()[place];
    EXPECT(pilot.pilot_id == ids[place] && state.mechs[place].pilot_id == ids[place]);
    EXPECT((pilot.mech != nullptr) == (ids[place] != 0));
    if (pilot.mech == nullptr) continue;
    EXPECT((teams & pilot.mech->team) == 0 && pilot.mech->enemies == ~pilot.mech->team);
    teams |= pilot.mech->team;
  }
  // No two of them have begun in the same spot.
  for (size_t one : {1, 2, 9, 15}) {
    for (size_t other : {1, 2, 9, 15}) {
      if (one == other) continue;
      float distance_sq = 0;
      for (size_t axis = 0; axis < 3; ++axis) {
        const float apart = round.world.pilots()[one].spawn_position[axis] -
                            round.world.pilots()[other].spawn_position[axis];
        distance_sq += apart * apart;
      }
      EXPECT(distance_sq > 1.0f);
    }
  }
}

TEST(many_mechs_give_a_kill_to_the_place_that_made_it) {
  std::vector<uint32_t> ids(kDedicatedPlaces, 0);
  ids[0] = 11;
  ids[4] = 22;
  ids[15] = 33;
  Round round("many_kill", ids);
  if (!round.world.is_loaded()) return;
  // Both in front of the shooter, so that only the aim decides.
  constexpr std::array<float, 3> kDryGround = {-3171.0f, -29.0f, -1461.0f};
  round.put(4, {kDryGround[0], kDryGround[1], kDryGround[2] + 150.0f}, 0.0f);
  round.put(15, kDryGround, 0.0f);
  round.put(0, {kDryGround[0] + 40.0f, kDryGround[1], kDryGround[2]}, 0.0f);
  round.run(kStepsPerSecond);
  EXPECT(round.destroy(4, 15));
  EXPECT(round.destroyed_by(15) == 4 && round.destroyed_by(0) == kNoPlace);
  const znet::DedicatedScoreboard& board = round.rules.board();
  for (size_t place = 0; place < kDedicatedPlaces; ++place) {
    EXPECT(board.scores[place].kills == (place == 4 ? 1 : 0));
    EXPECT(board.scores[place].suicides == 0);
  }
  // It comes back, far from both others.
  round.run(static_cast<int>(RoundRules::kMostStepsUntilRespawn) + 5);
  EXPECT(round.destroyed_by(15) == kNoPlace && round.rules.respawns(15) == 1);
}

TEST(many_mechs_come_and_go_while_the_others_play) {
  Round round("many_come_and_go", {11, 22, 33});
  if (!round.world.is_loaded()) return;
  round.run(kStepsPerSecond);

  // One leaves. That is nobody's kill, and no new mech comes for it.
  round.world.remove_pilot(1);
  EXPECT(round.destroyed_by(1) == znet::kByServer);
  round.run(static_cast<int>(RoundRules::kMostStepsUntilRespawn) + 5);
  EXPECT(round.world.pilots()[1].pilot_id == 0 && round.world.state().mechs[1].pilot_id == 0);
  EXPECT(round.standing_mechs() == 2 && round.rules.respawns(1) == 0);
  for (const znet::DedicatedScore& score : round.rules.board().scores) {
    EXPECT(score.kills == 0 && score.suicides == 0);
  }

  // A place that nobody has had yet: there the mech is at once.
  EXPECT(round.world.set_new_pilot(7, 77, std::nullopt, true));
  EXPECT(round.world.pilots()[7].mech != nullptr && round.destroyed_by(7) == kNoPlace);
  EXPECT(round.standing_mechs() == 3);
  // In the empty place by the next return.
  EXPECT(round.world.set_new_pilot(1, 44, std::nullopt, true));
  round.run(3);
  EXPECT(round.destroyed_by(1) == kNoPlace && round.standing_mechs() == 4);
  EXPECT(round.world.state().mechs[1].pilot_id == 44);
  round.controls[1].throttle = round.controls[7].throttle = znet::DedicatedControls::kFull;
  round.run(3 * kStepsPerSecond);
  const znet::DedicatedWorldState state = round.world.state();
  EXPECT(state.mechs[1].stride != 0 && state.mechs[7].stride != 0);

  // All leave, and the world goes on without anybody.
  for (size_t place : {0, 1, 2, 7}) round.world.remove_pilot(place);
  round.run(static_cast<int>(RoundRules::kMostStepsUntilRespawn) + 5);
  EXPECT(round.standing_mechs() == 0);
  EXPECT(round.world.set_new_pilot(2, 55, std::nullopt, true));
  round.run(3);
  EXPECT(round.standing_mechs() == 1 && round.destroyed_by(2) == kNoPlace);
}

TEST(many_mechs_what_a_pilot_who_left_still_hits_is_nobodys_kill) {
  Round round("many_late_hit", {11, 22, 33});
  if (!round.world.is_loaded()) return;
  round.run(kStepsPerSecond);
  round.world.remove_pilot(1);
  const auto hit_by_place_1 = [&](size_t victim) {
    round.mech(victim).attacker = &round.mech(1);
    round.mech(victim).torso->set_internal(0, 0);
    EXPECT(round.destroyed_by(victim) == znet::kByServer);
  };
  hit_by_place_1(0);
  round.run(kStepsPerSecond);
  // The next pilot does not get it either, as long as the old mech lies there.
  EXPECT(round.world.set_new_pilot(1, 44, std::nullopt, true));
  hit_by_place_1(2);
  round.run(2);
  for (const znet::DedicatedScore& score : round.rules.board().scores) {
    EXPECT(score.kills == 0 && score.suicides == 0);
  }
}

// The original's landing can put a destroyed mech back on its feet.
TEST(many_mechs_leave_none_behind_that_stands_in_an_empty_place) {
  Round round("many_standing_wreck", {11, 22});
  if (!round.world.is_loaded()) return;
  round.run(kStepsPerSecond);
  round.world.remove_pilot(1);
  constexpr int kStanding = 0;  // Mech::anim_state
  for (uint32_t i = 0; i + 5 < RoundRules::kMostStepsUntilRespawn; ++i) {
    round.mech(1).anim_state = kStanding;  // also when the fall's last motion ends
    round.step();
  }
  EXPECT(round.mech(1).active && round.world.pilots()[1].pilot_id == 22);
  round.run(15 * kStepsPerSecond);
  EXPECT(!round.mech(1).active && round.world.pilots()[1].pilot_id == 0);
}

// The orders of a new pilot who quits at once can reach the world together, and the
// others must not notice it (it ended the round once).
TEST(many_mechs_loop_survives_a_pilot_who_joins_and_quits_at_once) {
  Round round("many_join_and_quit", {11, 22});
  if (!round.world.is_loaded()) return;
  round.run(kStepsPerSecond);
  round.world.remove_pilot(1);
  round.run(static_cast<int>(RoundRules::kMostStepsUntilRespawn) + 5);
  EXPECT(round.world.pilots()[1].pilot_id == 0);

  std::array<int, 2> orders = {}, reports = {};
  EXPECT(open_pipe(&orders) && open_pipe(&reports));
  mw3server::WorldLoop loop(&round.world, Round::without_limits(), orders[0], reports[1]);
  EXPECT(loop.make_pipes_nonblocking());
  std::vector<uint8_t> bytes;
  mw3server::append_world_order({mw3server::WorldOrderKind::kStart, 0, 0, {}, {}}, &bytes);
  mw3server::append_world_order({mw3server::WorldOrderKind::kNewPilot, 1, 33, {}, {}}, &bytes);
  mw3server::append_world_order({mw3server::WorldOrderKind::kPilotLeft, 1, 33, {}, {}}, &bytes);
  EXPECT(::write(orders[1], bytes.data(), static_cast<unsigned>(bytes.size())) ==
         static_cast<int>(bytes.size()));

  // The loop ends when the orders pipe is closed. Until then it makes some steps.
  std::thread closer([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    ::close(orders[1]);
  });
  const volatile std::sig_atomic_t is_stopped = 0;
  EXPECT(loop.run(&is_stopped));
  closer.join();
  ::close(reports[1]);
  EXPECT(reports_are_valid(reports[0]));
  ::close(reports[0]);
  ::close(orders[0]);
}

// Each mech's own missiles are safe from its anti-missile system, all others are not. The
// original knows only the player's side and the enemy's.
TEST(many_mechs_shoot_down_everybody_elses_missiles) {
  Round round("many_ams", {11, 22, 33});
  if (!round.world.is_loaded()) return;
  const mech3::Ams::IsEnemyShot is_enemy_shot = mech3::world().is_enemy_shot;
  EXPECT(is_enemy_shot != nullptr);
  if (is_enemy_shot == nullptr) return;
  zwep::Projectile far_missile, near_missile;
  far_missile.owner = round.mech(1).node;
  far_missile.position.x = 60.0f;
  near_missile.owner = round.mech(2).node;
  near_missile.position.x = 20.0f;
  mech3::radar_add(&far_missile, false);
  mech3::radar_add(&near_missile, true);
  const auto found_by = [&](size_t place) {
    mech3::Ams ams(150.0f, 0.6f, 100);
    const bool has_found = ams.find_enemy_shot(round.mech(place), {}, is_enemy_shot);
    return has_found ? ams.target : nullptr;
  };
  EXPECT(found_by(0) == &near_missile);
  EXPECT(found_by(1) == &near_missile);
  EXPECT(found_by(2) == &far_missile);
  far_missile.position.x = 200.0f;  // out of range
  EXPECT(found_by(2) == nullptr);
  mech3::radar_clear();
}

TEST(many_mechs_fill_every_place) {
  std::vector<uint32_t> ids;
  for (uint32_t id = 1; id <= kDedicatedPlaces; ++id) ids.push_back(id);
  Round round("many_full", ids);
  if (!round.world.is_loaded()) return;
  EXPECT(round.standing_mechs() == static_cast<int>(kDedicatedPlaces));
  for (size_t place = 0; place < kDedicatedPlaces; ++place) {
    round.controls[place].throttle = znet::DedicatedControls::kFull;
    round.controls[place].turn = static_cast<int16_t>(4000 * static_cast<int>(place % 5));
    round.controls[place].target_place = static_cast<uint8_t>((place + 1) % kDedicatedPlaces);
    round.controls[place].is_trigger_down = true;
  }
  round.run(20 * kStepsPerSecond);
  znet::WireWriter writer;
  znet::write_world_state(&writer, round.world.state());
  EXPECT(writer.b.size() == znet::kMostDedicatedWorldStateBytes);
  znet::WireReader reader(writer.b.data(), writer.b.size());
  znet::DedicatedWorldState copy;
  EXPECT(znet::read_world_state(&reader, &copy));
  for (size_t place = 0; place < kDedicatedPlaces; ++place) {
    EXPECT(copy.mechs[place].pilot_id == ids[place]);
  }
}
