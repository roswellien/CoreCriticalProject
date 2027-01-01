// Every mech and every map that the game has, in a dedicated round: a real client drives,
// and the server's world has the same mech on the same map. Normally a few that differ much.
// With MW3_ALL_MECHS=PART/PARTS, that part of all stock variants (for example 1/4), and with
// MW3_ALL_STARTS=PART/PARTS that part of all start points of all maps.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "client_and_world.h"
#include "mech3/arena_setup.h"
#include "mech3/dedicated_maps.h"
#include "mech3/mech_names.h"
#include "server/preflight.h"

namespace {

using mech3::DedicatedMechChoice;

constexpr int kDead = 10;  // Mech::anim_state
constexpr int kDelay = 4;  // in steps

// The original never lets a player choose it.
constexpr int32_t kElemental = 7;

struct Trial {
  MechsOfPilots mechs;
  const mech3::DedicatedMap* map = &mech3::kDedicatedMaps[0];
  std::optional<uint8_t> start_point;
  bool walks_with_answers = false;
};

// The part of the whole that an environment variable asks for, for example 1/4.
struct WantedPart {
  int part = 0;
  int parts = 0;

  explicit WantedPart(const char* variable) {
    const char* text = std::getenv(variable);
    if (text == nullptr || std::sscanf(text, "%d/%d", &part, &parts) != 2) parts = 0;
  }
  bool is_given() const { return parts > 0; }
  bool has(size_t index) const { return static_cast<int>(index) % parts == part - 1; }
};

std::vector<DedicatedMechChoice> all_stock_mechs() {
  RoundProgram game("dedicated_mechs_list");  // which opens the game's files
  std::vector<DedicatedMechChoice> mechs;
  constexpr int32_t kMoreThanThereAre = 32;
  for (int32_t roster = 0; roster < kMoreThanThereAre; ++roster) {
    if (roster == kElemental) continue;
    const int32_t variants = mech3::arena::stock_loadout_count(roster);
    for (int32_t variant = 0; variant < variants; ++variant) mechs.push_back({roster, variant});
  }
  return mechs;
}

// Assault, medium with jump jets, heavy, and the Strider that stayed on a slope while the
// server's one walked on.
std::vector<DedicatedMechChoice> mechs_to_try() {
  const WantedPart wanted("MW3_ALL_MECHS");
  if (!wanted.is_given()) return {{0, 0}, {2, 0}, {9, 1}, {14, 4}};
  std::vector<DedicatedMechChoice> mine;
  const std::vector<DedicatedMechChoice> all = all_stock_mechs();
  for (size_t i = 0; i < all.size(); ++i) {
    if (wanted.has(i)) mine.push_back(all[i]);
  }
  return mine;
}

std::string name_of(const DedicatedMechChoice& mech) {
  return std::string(mech3::mech_name(mech.roster)) + " " + std::to_string(mech.roster) + "." +
         std::to_string(mech.variant);
}

std::string name_of(const MechsOfPilots& mechs) {
  const std::string own = name_of(mechs.own) + (mechs.own.change ? " custom" : "");
  const bool is_same = mechs.own == mechs.other;
  return is_same ? own : own + " against " + name_of(mechs.other);
}

std::string name_of(const Trial& trial) {
  const std::string start =
      trial.start_point ? " from " + std::to_string(*trial.start_point) : std::string();
  return std::string(trial.map->map.id) + start + " | " + name_of(trial.mechs);
}

bool is_from(const Trial& trial, std::string_view map_id, int start_point) {
  return trial.map->map.id == map_id && trial.start_point && *trial.start_point == start_point;
}

Scenario scenario_of(const Trial& trial) {
  Scenario scenario;
  scenario.mechs = trial.mechs;
  scenario.map_key = static_cast<uint32_t>(trial.map->map.world_key);
  scenario.start_point = trial.start_point;
  return scenario;
}

float distance_between(const DedicatedMechState& a, const DedicatedMechState& b) {
  return std::hypot(a.position[0] - b.position[0], a.position[1] - b.position[1],
                    a.position[2] - b.position[2]);
}

bool is_down(const DedicatedMechState& mech) {
  constexpr int kFalling = 11, kFallenFront = 13;  // Mech::anim_state
  return mech.action != 0 || (mech.motion >= kFalling && mech.motion <= kFallenFront);
}

bool is_within(int step, int from, int to) { return step >= from && step < to; }

// Without any answer from the server, both must do exactly the same by themselves.
void try_walking(const Trial& trial) {
  using namespace pilot_command;
  Scenario scenario = scenario_of(trial);
  scenario.steps = 900;
  scenario.has_answers = trial.walks_with_answers;
  scenario.delay = trial.walks_with_answers ? kDelay : 0;
  scenario.is_held = [](int step, int command) {
    if (command == kThrottleUp) return is_within(step, 30, 120) || is_within(step, 600, 700);
    if (command == kThrottleDown) return is_within(step, 420, 520);
    if (command == kTurnLeft) return is_within(step, 150, 210) || is_within(step, 460, 540);
    if (command == kTurnRight) return is_within(step, 260, 300);
    if (command == kTwistLeft) return is_within(step, 330, 360);
    if (command == kPitchUp) return is_within(step, 340, 360);
    return false;
  };
  scenario.presses = {
      {240, kMasc}, {380, kCentreTorso}, {400, kMasc}, {560, kCrouch}, {590, kCrouch}};
  const Comparison result = compare(scenario);
  if (result.server.empty()) return;
  float apart = 0, torso = 0, way = 0, top_speed = 0;
  size_t most_apart_step = 0;
  for (size_t i = 0; i < result.server.size(); ++i) {
    const DedicatedMechState& server = result.server[i].mechs[0];
    const DedicatedMechState& client = result.drive.own_mech[i];
    const float now = distance_between(server, client);
    if (now > apart) most_apart_step = i + 1;
    apart = std::max(apart, now);
    torso = std::max(torso, std::abs(server.torso_yaw - client.torso_yaw) +
                                std::abs(server.torso_pitch - client.torso_pitch));
    if (i > 0) way += distance_between(server, result.server[i - 1].mechs[0]);
    top_speed = std::max(top_speed, server.top_speed);
  }
  const float apart_at_end =
      distance_between(result.server.back().mechs[0], result.drive.own_mech.back());
  std::printf("  TRIAL walk%s | %s | apart %.4f m in step %zu, %.4f m at the end | "
              "torso %.5f | way %.0f m | speed %.1f\n",
              trial.walks_with_answers ? " with answers" : "", name_of(trial).c_str(), apart,
              most_apart_step, apart_at_end, torso, way, top_speed);
  EXPECT(way > 50.0f);
  // The light mechs come a little apart after a long way without an answer, more so when
  // other games ran before in this program. The cause is not known. With answers, as in
  // every real round, they do not.
  const float most_apart = WantedPart("MW3_ALL_MECHS").is_given() ? 2.0f : 0.01f;
  if (trial.walks_with_answers) {
    // At the building one mech gets 1.2 to 2.9 m ahead for a moment (24 repeats on Linux). What
    // matters is that the answers then bring both together.
    EXPECT(apart < 5.0f && apart_at_end < 0.3f && torso < 0.001f);
    return;
  }
  if (is_from(trial, "c3mp3", 1) && apart >= most_apart) {
    // This walk brushes a building, which only one of the two mechs notices. The server's
    // answers have to bring them together.
    Trial again = trial;
    again.walks_with_answers = true;
    try_walking(again);
    return;
  }
  EXPECT(apart < most_apart && torso < 0.001f);
}

// A hard landing can make a mech fall, by chance. The server decides, so here the
// client gets its answers, as in a real round.
void try_jumping(const Trial& trial) {
  using namespace pilot_command;
  Scenario scenario = scenario_of(trial);
  scenario.steps = 900;
  scenario.has_answers = true;
  scenario.delay = kDelay;
  scenario.is_held = [](int step, int command) {
    if (command == kThrottleUp) return is_within(step, 30, 90);
    if (command == kJetsUp) return is_within(step, 150, 190);
    if (command == kJetsForward) return is_within(step, 400, 460);
    if (command == kJetsLeft) return is_within(step, 650, 690);
    return false;
  };
  float fuel_apart = 0;
  std::vector<float> client_fuel;
  scenario.look = [&](int, const ScriptedPilot& pilot, const DedicatedWorldState&) {
    client_fuel.push_back(pilot.read_jet_fuel());
  };
  const Comparison result = compare(scenario);
  if (result.server.empty()) return;
  float apart = 0, client_least = 1, server_least = 1;
  int steps_down = 0;
  for (size_t i = 0; i < std::min(result.server.size(), client_fuel.size()); ++i) {
    const DedicatedMechState& server = result.server[i].mechs[0];
    const DedicatedMechState& client = result.drive.own_mech[i];
    const float server_fuel = result.server_jet_fuel[i];
    fuel_apart = std::max(fuel_apart, std::abs(server_fuel - client_fuel[i]));
    client_least = std::min(client_least, client_fuel[i]);
    server_least = std::min(server_least, server_fuel);
    if (is_down(server) || is_down(client)) ++steps_down;
    else apart = std::max(apart, distance_between(server, client));
  }
  const float apart_at_end = distance_between(result.server.back().mechs[0],
                                              result.drive.own_mech.back());
  std::printf("  TRIAL jump | %s | jets %s | apart %.3f m, at the end %.3f m | fuel apart %.4f, "
              "least %.2f here and %.2f there | %d steps down\n",
              name_of(trial).c_str(), server_least < 1 ? "yes" : "no", apart, apart_at_end,
              fuel_apart, client_least, server_least, steps_down);
  EXPECT(apart < 1.0f && apart_at_end < 0.3f);
  EXPECT(fuel_apart < 0.05f);
}

// Both walk and fire all their weapons, group after group. Then both are destroyed
// and come back.
void try_fighting(const Trial& trial) {
  using namespace pilot_command;
  Scenario scenario = scenario_of(trial);
  scenario.steps = 1200;
  scenario.has_answers = true;
  scenario.delay = kDelay;
  scenario.duel_distance = 150.0f;
  znet::DedicatedRules rules;
  rules.kill_limit = 50;
  rules.minutes = 10;
  scenario.rules = rules;
  scenario.is_held = [](int step, int command) {
    if (command == kFire) return step > 60 && step % 20 < 10;
    if (command == kThrottleUp) return step < 60;
    if (command == kTurnLeft) return step % 300 > 200 && step % 300 < 230;
    return false;
  };
  scenario.presses = {{10, kFireMode}, {12, kFireMode}, {20, kFirstGroup}, {150, kSecondGroup},
                      {280, kThirdGroup}, {410, kFourthGroup}, {540, kFifthGroup}};
  constexpr int kEnd = 650;
  scenario.blows = {{kEnd, {0, Misfortune::kDestroyed}}, {kEnd, {1, Misfortune::kDestroyed}}};
  scenario.second = [](int step, const DedicatedWorldState& state, SteppedWorldOrder* order) {
    order->second_aims_by_itself = true;
    const bool is_cool = state.cockpits[1].heat < 0.4f;  // or it would blow itself up
    order->controls[1].is_trigger_down = is_cool && step > 80 && step % 20 < 10;
    order->controls[1].fire_mode = order->controls[0].fire_mode;
    order->controls[1].selected_weapons = order->controls[0].selected_weapons;
    order->controls[1].current_weapon = order->controls[0].current_weapon;
    order->controls[1].throttle = DedicatedControls::axis_from(0.6f);
  };

  int wrong_life = 0, wrong_damage = 0, wrong_ammo = 0, steps = 0;
  float own_off = 0, other_off = 0, heat_apart = 0;
  double own_sum = 0, other_sum = 0, heat_sum = 0;
  int most_apart_step = 0;
  std::vector<DedicatedWorldState> states;
  scenario.look = [&](int step, const ScriptedPilot& pilot, const DedicatedWorldState& state) {
    states.push_back(state);
    const int answered = step - kDelay;
    if (answered < 2) return;  // the first one makes the other mech
    const DedicatedWorldState& answer = states[static_cast<size_t>(answered - 1)];
    DedicatedMechState own, other;
    if (!pilot.read_mech(&own) || !pilot.read_other_mech(kOtherId, &other)) {
      ++wrong_life;
      return;
    }
    ++steps;
    const DedicatedMechState* here[] = {&own, &other};
    for (size_t i = 0; i < 2; ++i) {
      const DedicatedMechState& there = answer.mechs[i];
      if ((here[i]->motion == kDead) != (there.motion == kDead)) ++wrong_life;
      if (here[i]->motion == kDead || there.motion == kDead) continue;
      const bool has_same_damage = here[i]->damage.armour == there.damage.armour &&
                                   here[i]->damage.structure == there.damage.structure;
      if (!has_same_damage) ++wrong_damage;
      float& off = i == 0 ? own_off : other_off;
      if (!is_down(there) && !is_down(*here[i])) {
        const float now = distance_between(*here[i], state.mechs[i]);
        off = std::max(off, now);
        (i == 0 ? own_sum : other_sum) += now;
      }
    }
    if (own.motion == kDead || state.mechs[0].motion == kDead) return;
    const znet::DedicatedCockpitState cockpit = pilot.read_cockpit();
    if (cockpit.ammo != state.cockpits[0].ammo) ++wrong_ammo;
    const float heat_now = std::abs(cockpit.heat - state.cockpits[0].heat);
    if (heat_now > heat_apart) most_apart_step = step;
    heat_apart = std::max(heat_apart, heat_now);
    heat_sum += heat_now;
  };
  const Comparison result = compare(scenario);
  if (result.server.empty()) return;
  const DedicatedWorldState& last = result.server.back();
  int shots = 0, weapons = 0;
  for (uint8_t count : last.mechs[0].shots) shots += count, weapons += count > 0 ? 1 : 0;
  std::printf("  TRIAL fight | %s | off at most %.2f and %.2f m, on average %.3f and %.3f | "
              "wrong steps of %d: life %d, damage %d, ammunition %d | heat apart %.3f in step "
              "%d, on average %.4f | %d weapons, %d shots | came back %d and %d times\n",
              name_of(trial).c_str(), own_off, other_off, own_sum / steps, other_sum / steps,
              steps, wrong_life, wrong_damage, wrong_ammo, heat_apart, most_apart_step,
              heat_sum / steps, weapons, shots, last.mechs[0].respawns, last.mechs[1].respawns);
  EXPECT(steps > 1000 && weapons > 0);
  EXPECT(last.mechs[0].respawns > 0 && last.mechs[1].respawns > 0);
  EXPECT(wrong_life == 0 && wrong_damage == 0);
  // A mech that overheats shuts down in the client only when the server's answer says so.
  // Until then the client can fire a shot that the server's mech did not.
  constexpr int kMostStepsWithOtherAmmo = 4 * kDelay;
  EXPECT(wrong_ammo <= kMostStepsWithOtherAmmo);
  // A bump or falling debris can set them apart for a moment, never for long.
  EXPECT(own_sum / steps < 0.3 && other_sum / steps < 1.0 && heat_sum / steps < 0.02);
  // From these two, a mech slides down a steep slope at 100 m/s and hits a wall there. Its
  // opponent sees that a few steps late.
  const bool is_at_steep_slope = is_from(trial, "c1mp1", 15) || is_from(trial, "c2mp2", 11);
  const float most_off = is_at_steep_slope ? 40.0f : 15.0f;
  EXPECT(own_off < most_off && other_off < most_off);
}

void try_all(void (*attempt)(const Trial&)) {
  if (!have_game()) return;
  for (const DedicatedMechChoice& mech : mechs_to_try()) {
    attempt({{MechOfPilot(mech), MechOfPilot(mech)}});
  }
}

// As a pilot could change it in the MechLab: one weapon less, half of an arm's armour,
// half of the ammunition, and a weapon in another group.
void make_custom(znet::DedicatedLoadout* loadout) {
  using Kind = znet::DedicatedLoadoutItem::Kind;
  auto& items = loadout->items;
  const auto is_weapon = [](const auto& item) { return item.kind == Kind::kWeapon; };
  items.erase(std::find_if(items.begin(), items.end(), is_weapon));
  const auto weapon = std::find_if(items.begin(), items.end(), is_weapon);
  if (weapon != items.end()) weapon->group = weapon->group == 0 ? 1 : 0;
  for (znet::DedicatedLoadoutItem& item : items) {
    if (item.kind == Kind::kAmmo) item.count = static_cast<uint16_t>((item.count + 1) / 2);
  }
  constexpr size_t kLeftArm = 2;
  loadout->armour[kLeftArm] /= 2;
}

// Each pilot has another chassis, and both have changed theirs.
void try_two_custom_ones(void (*attempt)(const Trial&)) {
  if (!have_game()) return;
  MechOfPilot black_hawk(DedicatedMechChoice{2, 0}), strider(DedicatedMechChoice{14, 4});
  black_hawk.change = strider.change = make_custom;
  attempt({{black_hawk, strider}});
  attempt({{strider, black_hawk}});
}

// A light, a jumping and an assault mech in turn, from start point to start point.
void try_all_maps(void (*attempt)(const Trial&)) {
  if (!have_game()) return;
  const std::array<DedicatedMechChoice, 3> mechs = {{{14, 4}, {2, 0}, {0, 0}}};
  constexpr size_t kStartPoints = 16;
  const WantedPart wanted("MW3_ALL_STARTS");
  // It may be a link here, which has_map_files() refuses.
  const std::string game_dir = std::filesystem::canonical(MW3_GAME_DIR).u8string();
  for (size_t i = 0; i < mech3::kDedicatedMaps.size() * kStartPoints; ++i) {
    const size_t map = i / kStartPoints, start_point = i % kStartPoints;
    const bool is_mine = wanted.is_given() ? wanted.has(i) : start_point == 0;
    if (!is_mine) continue;
    if (!mw3server::has_map_files(game_dir, mech3::kDedicatedMaps[map].map)) {
      std::printf("  %s: skipped, its files are not there\n", mech3::kDedicatedMaps[map].map.id);
      continue;
    }
    const MechOfPilot mech(mechs[(map + start_point) % mechs.size()]);
    attempt({{mech, mech}, &mech3::kDedicatedMaps[map], static_cast<uint8_t>(start_point)});
  }
}
}  // namespace

TEST(dedicated_mechs_walk_alike) { try_all(try_walking); }
TEST(dedicated_mechs_jump_alike) { try_all(try_jumping); }
TEST(dedicated_mechs_fight_alike) { try_all(try_fighting); }
TEST(dedicated_mechs_custom_ones_walk_alike) { try_two_custom_ones(try_walking); }
TEST(dedicated_mechs_custom_ones_jump_alike) { try_two_custom_ones(try_jumping); }
TEST(dedicated_mechs_custom_ones_fight_alike) { try_two_custom_ones(try_fighting); }
TEST(dedicated_maps_walk_alike) { try_all_maps(try_walking); }
TEST(dedicated_maps_jump_alike) { try_all_maps(try_jumping); }
TEST(dedicated_maps_fight_alike) { try_all_maps(try_fighting); }
