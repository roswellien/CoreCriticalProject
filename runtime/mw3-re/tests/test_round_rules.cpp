#include "server/round_rules.h"

#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "check.h"
#include "gamez/znetwork/znet_dplay.h"
#include "mech3/mech_net.h"
#include "server/world_protocol.h"

using mw3server::RoundRules;
using znet::DedicatedLimit;
using znet::DedicatedRules;
using znet::kNoPlace;

namespace {

using Fates = std::array<RoundRules::MechFate, znet::kDedicatedPlaces>;

const Fates kNobodyDestroyed;
const Fates kSecondLiesDestroyed = {{{kNoPlace, false}, {0, true}}};
constexpr uint32_t kStepsPerMinute = 60 * znet::kDedicatedStepsPerSecond;

DedicatedRules without_limits() {
  DedicatedRules rules;
  rules.kill_limit = rules.minutes = znet::kDedicatedNoLimit;
  return rules;
}

void run(RoundRules* rules, uint32_t steps, const Fates& fates) {
  for (uint32_t i = 0; i < steps; ++i) rules->finish_step(fates);
}

// The victim's mech is destroyed, and comes back at once.
void kill(RoundRules* rules, size_t victim, uint8_t killer) {
  Fates fates = kNobodyDestroyed;
  fates[victim].destroyed_by = killer;
  rules->finish_step(fates);
  rules->note_respawn(victim);
}

// The original's own count, as the hosting player's game keeps it.
struct OriginalGame {
  static inline std::array<int, 2> kills, suicides;
  int32_t end_state = 0;
  float clock_next = 0;
  static inline mech3::NetGameFields fields;
  mech3::NetCalls saved_calls = mech3::net_calls();

  explicit OriginalGame(int kill_limit) {
    kills = suicides = {};
    fields = mech3::NetGameFields{};
    const bool has_limit = kill_limit != znet::kDedicatedNoLimit;
    fields.score_limit = has_limit ? kill_limit : 0x7fffffff;
    fields.end_state = &end_state;
    fields.clock_next = &clock_next;
    mech3::NetCalls& calls = mech3::net_calls();
    calls = mech3::NetCalls{};
    calls.game = [] { return &fields; };
    calls.team_of = [](uint32_t player) { return player; };
    calls.lobby_kill = [](uint32_t player) { ++kills[player - 1]; };
    calls.lobby_suicide = [](uint32_t player) { ++suicides[player - 1]; };
    // MultiplayerGame::score_of() without teams
    calls.lobby_score = [](uint32_t player) { return kills[player - 1] - suicides[player - 1]; };
  }
  ~OriginalGame() { mech3::net_calls() = saved_calls; }
};

}  // namespace

TEST(round_rules_count_as_the_original_does) {
  znet::Session& session = znet::session();
  session.local = std::make_unique<znet::Player>();
  session.local->id = 1;
  session.host_id = 1;
  EXPECT(znet::is_host());

  std::mt19937 random(1151);
  for (const int limit : {1, 5, 10, 20, 40, 100}) {
    DedicatedRules settings = without_limits();
    settings.kill_limit = static_cast<uint8_t>(limit);
    RoundRules rules(settings);
    OriginalGame original(limit);
    for (int death = 0; death < 300; ++death) {
      const size_t victim = random() % 2;
      const uint8_t killer = static_cast<uint8_t>(random() % 3 == 0 ? victim : 1 - victim);
      kill(&rules, victim, killer);
      mech3::net_score_kill(static_cast<uint32_t>(victim + 1), killer + 1u);
      for (size_t i = 0; i < 2; ++i) {
        EXPECT(rules.board().scores[i].kills == OriginalGame::kills[i]);
        EXPECT(rules.board().scores[i].suicides == OriginalGame::suicides[i]);
      }
      EXPECT(static_cast<int>(rules.board().limit_reached) == original.end_state);
    }
    EXPECT((rules.board().limit_reached == DedicatedLimit::kKills) == (limit != 100));
  }
  session = znet::Session{};
}

TEST(round_rules_count_each_death_once) {
  RoundRules rules(without_limits());
  run(&rules, 100, kSecondLiesDestroyed);
  EXPECT(rules.board().scores[0].kills == 1 && rules.board().scores[1].suicides == 0);
  // Both at once: a kill for each.
  RoundRules both(without_limits());
  run(&both, 100, {{{1, false}, {0, false}}});
  EXPECT(both.board().scores[0].kills == 1 && both.board().scores[1].kills == 1);
  // Taken out by the server for a new pilot: nobody's kill, but it comes back like any other.
  RoundRules replaced(without_limits());
  const Fates taken_out = {{{kNoPlace, false}, {znet::kByServer, true}}};
  run(&replaced, 300, taken_out);
  EXPECT(replaced.board().scores[0].kills == 0 && replaced.board().scores[1].suicides == 0);
  EXPECT(replaced.may_respawn(1));
  // More suicides than kills are not shown.
  RoundRules clumsy(without_limits());
  kill(&clumsy, 0, 0);
  EXPECT(clumsy.board().scores[0].total() == -1 && clumsy.board().scores[0].shown() == 0);
}

TEST(round_rules_bring_a_mech_back_after_the_originals_time) {
  RoundRules rules(without_limits());
  EXPECT(!rules.may_respawn(0) && !rules.may_respawn(1));
  run(&rules, 300, {{{kNoPlace, false}, {0, false}}});  // still falling
  EXPECT(!rules.may_respawn(1));
  rules.finish_step(kSecondLiesDestroyed);
  int steps = 0;
  while (!rules.may_respawn(1) && steps < 1000) rules.finish_step(kSecondLiesDestroyed), ++steps;
  EXPECT(steps == 214);  // the first step after more than 7.1 seconds
  EXPECT(!rules.may_respawn(0));
  run(&rules, 1000, kSecondLiesDestroyed);  // its pilot is away
  EXPECT(rules.may_respawn(1) && rules.respawns(1) == 0);
  rules.note_respawn(1);
  EXPECT(!rules.may_respawn(1) && rules.respawns(1) == 1 && rules.respawns(0) == 0);
  run(&rules, 1000, kNobodyDestroyed);
  EXPECT(!rules.may_respawn(1));

  DedicatedRules settings = without_limits();
  settings.has_respawn = false;
  RoundRules one_life(settings);
  run(&one_life, 1000, kSecondLiesDestroyed);
  EXPECT(!one_life.may_respawn(1));
}

TEST(round_rules_do_not_wait_for_ever_for_a_wreck_to_rest) {
  RoundRules rules(without_limits());
  run(&rules, 10, {{{kNoPlace, false}, {0, false}}});
  run(&rules, RoundRules::kMostStepsUntilRespawn - 10, kNobodyDestroyed);  // on its feet again
  EXPECT(!rules.may_respawn(1));
  run(&rules, 1, kNobodyDestroyed);
  EXPECT(rules.may_respawn(1) && !rules.may_respawn(0));
  EXPECT(rules.board().scores[0].kills == 1);
  rules.note_respawn(1);
  EXPECT(!rules.may_respawn(1));
}

TEST(round_rules_end_by_time) {
  DedicatedRules settings;
  settings.minutes = 5;
  RoundRules rules(settings);
  EXPECT(rules.board().steps_left == 5 * kStepsPerMinute);
  run(&rules, 5 * kStepsPerMinute - RoundRules::kStepsAfterLimit, kNobodyDestroyed);
  EXPECT(rules.board().limit_reached == DedicatedLimit::kNone);
  run(&rules, 1, kNobodyDestroyed);
  EXPECT(rules.board().limit_reached == DedicatedLimit::kTime);
  // Kills of the last seconds count, but the time stays the reason.
  for (int i = 0; i < 10; ++i) kill(&rules, 1, 0);
  EXPECT(rules.board().scores[0].kills == 10);
  EXPECT(rules.board().limit_reached == DedicatedLimit::kTime);
  EXPECT(rules.board().steps_left == RoundRules::kStepsAfterLimit - 11);
  run(&rules, 1000, kNobodyDestroyed);
  EXPECT(rules.board().steps_left == 0);

  RoundRules endless(without_limits());
  run(&endless, 100 * kStepsPerMinute, kNobodyDestroyed);
  EXPECT(endless.board().steps_left == znet::kNoEndInSight);
}

TEST(round_rules_end_three_seconds_after_the_last_kill) {
  DedicatedRules settings = without_limits();
  settings.kill_limit = 1;
  RoundRules rules(settings);
  run(&rules, 1000, kNobodyDestroyed);
  kill(&rules, 0, 1);
  EXPECT(rules.board().limit_reached == DedicatedLimit::kKills);
  EXPECT(rules.board().steps_left == RoundRules::kStepsAfterLimit);
  run(&rules, RoundRules::kStepsAfterLimit, kNobodyDestroyed);
  EXPECT(rules.board().steps_left == 0);
}

TEST(round_rules_name_the_winner) {
  EXPECT(znet::winner_of({{{7, {3, 0}}, {9, {2, 0}}}}) == 7);
  EXPECT(znet::winner_of({{{7, {5, 4}}, {9, {2, 0}}}}) == 9);
  EXPECT(znet::winner_of({{{7, {5, 0}}, {9, {6, 1}}}}) == 0);
  EXPECT(znet::winner_of({{{7, {0, 0}}, {9, {0, 3}}}}) == 0);  // never below 0
}

TEST(round_rules_give_a_new_pilot_no_score) {
  RoundRules rules(without_limits());
  kill(&rules, 0, 1);
  kill(&rules, 1, 1);
  kill(&rules, 1, 0);
  rules.forget_score(1);
  EXPECT(rules.board().scores[1].kills == 0 && rules.board().scores[1].suicides == 0);
  EXPECT(rules.board().scores[0].kills == 1);
}

TEST(round_rules_travel_unchanged_and_checked) {
  DedicatedRules rules;
  rules.kill_limit = 40;
  rules.minutes = 30;
  rules.has_respawn = false;
  znet::WireWriter writer;
  write_rules(&writer, rules);
  EXPECT(writer.b.size() == znet::kDedicatedRulesBytes);
  znet::WireReader reader(writer.b.data(), writer.b.size());
  DedicatedRules read;
  EXPECT(read_rules(&reader, &read));
  EXPECT(read.kill_limit == 40 && read.minutes == 30 && !read.has_respawn);
  const std::vector<std::vector<uint8_t>> bad_ones = {
      {0, 10, 1}, {101, 10, 1}, {5, 0, 1}, {5, 101, 1}, {5, 10, 2}, {5, 10}};
  for (const std::vector<uint8_t>& bad : bad_ones) {
    znet::WireReader bad_reader(bad.data(), bad.size());
    EXPECT(!read_rules(&bad_reader, &read));
  }

  znet::DedicatedScoreboard board;
  board.scores = {{{3, 1}, {500, 2}}};
  board.limit_reached = DedicatedLimit::kKills;
  board.steps_left = 77;
  znet::WireWriter board_writer;
  constexpr znet::DedicatedPlaceMask kBothPlaces = 3;
  write_scoreboard(&board_writer, board, kBothPlaces);
  EXPECT(board_writer.b.size() == 2 * znet::kDedicatedScoreBytes + 1 + 4);
  znet::WireReader board_reader(board_writer.b.data(), board_writer.b.size());
  znet::DedicatedScoreboard read_board;
  EXPECT(read_scoreboard(&board_reader, &read_board, kBothPlaces));
  EXPECT(read_board.scores[1].kills == 500 && read_board.scores[0].suicides == 1);
  EXPECT(read_board.limit_reached == DedicatedLimit::kKills && read_board.steps_left == 77);
  board_writer.b[2 * znet::kDedicatedScoreBytes] = 3;  // no such limit
  znet::WireReader bad_reader(board_writer.b.data(), board_writer.b.size());
  EXPECT(!read_scoreboard(&bad_reader, &read_board, kBothPlaces));
}

TEST(round_rules_find_the_winner_among_many) {
  znet::DedicatedFinalScores scores;
  EXPECT(winner_of(scores) == 0);  // nobody is left
  scores[3] = {7, {2, 0}};
  EXPECT(winner_of(scores) == 7);
  scores[9] = {8, {4, 1}};
  scores[15] = {9, {3, 1}};
  EXPECT(winner_of(scores) == 8);
  scores[0] = {5, {3, 0}};  // three points, like the best one
  EXPECT(winner_of(scores) == 0);
  scores[1] = {6, {9, 5}};  // one more than both
  EXPECT(winner_of(scores) == 6);
  // A tie behind the winner decides nothing, and the table shows nobody below zero.
  for (znet::DedicatedFinalScore& line : scores) line.score = {0, 0};
  scores[3].score = {0, 2};
  EXPECT(winner_of(scores) == 0);
  // An empty place has no points that could win.
  scores = {};
  scores[2] = {0, {50, 0}};
  scores[4] = {3, {0, 0}};
  EXPECT(winner_of(scores) == 3);
}

TEST(round_rules_final_scores_and_pilots_travel_checked) {
  znet::DedicatedFinalScores scores;
  scores[2] = {7, {2, 1}};
  scores[15] = {9, {500, 3}};
  znet::WireWriter writer;
  write_final_scores(&writer, scores);
  znet::DedicatedFinalScores read;
  znet::WireReader reader(writer.b.data(), writer.b.size());
  EXPECT(read_final_scores(&reader, &read) && reader.remaining() == 0);
  EXPECT(read[0].pilot_id == 7 && read[0].score.kills == 2 && read[0].score.suicides == 1);
  EXPECT(read[1].pilot_id == 9 && read[1].score.kills == 500 && read[2].pilot_id == 0);
  for (size_t length = 0; length < writer.b.size(); ++length) {
    znet::WireReader too_short(writer.b.data(), length);
    EXPECT(!read_final_scores(&too_short, &read));
  }
  writer.b[0] = znet::kDedicatedPlaces + 1;
  writer.b.resize(1000, 1);
  znet::WireReader too_many(writer.b.data(), writer.b.size());
  EXPECT(!read_final_scores(&too_many, &read));

  znet::DedicatedPilotIds ids = {};
  ids[1] = 11;
  ids[15] = 12;
  znet::WireWriter ids_writer;
  write_pilot_ids(&ids_writer, ids);
  znet::DedicatedPilotIds read_ids;
  znet::WireReader ids_reader(ids_writer.b.data(), ids_writer.b.size());
  EXPECT(read_pilot_ids(&ids_reader, &read_ids) && read_ids == ids);
  const auto is_refused = [&](const std::vector<uint8_t>& bytes) {
    znet::WireReader bad(bytes.data(), bytes.size());
    return !read_pilot_ids(&bad, &read_ids);
  };
  EXPECT(is_refused({3, 0, 1, 0, 0, 0}));              // one is missing
  EXPECT(is_refused({3, 0, 1, 0, 0, 0, 1, 0, 0, 0}));  // one is there twice
  EXPECT(is_refused({1, 0, 0, 0, 0, 0}));              // nobody in a place that has somebody
  EXPECT(is_refused({1}) && is_refused({}));
}

// With three mechs, all destroyed in the same step, each kill is its destroyer's.
TEST(round_rules_count_kills_among_three) {
  RoundRules rules(without_limits());
  Fates fates;
  fates[0] = {1, false};
  fates[1] = {2, false};
  fates[2] = {0, false};
  rules.finish_step(fates);
  for (size_t place = 0; place < 3; ++place) {
    EXPECT(rules.board().scores[place].kills == 1 && rules.board().scores[place].suicides == 0);
  }
  for (size_t place = 3; place < znet::kDedicatedPlaces; ++place) {
    EXPECT(rules.board().scores[place].kills == 0);
  }
}
