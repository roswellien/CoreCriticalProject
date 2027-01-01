#include "mech3/dedicated_score.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>

#include "gamez/znetwork/znet_dplay.h"
#include "gamez/zutil/zutl_msgdll.h"
#include "mech3/app_mech.h"
#include "mech3/message_panel.h"
#include "mech3/pilot.h"

namespace mech3 {

namespace {
using znet::DedicatedLimit;
using znet::DedicatedScore;

struct ShownScore {
  std::array<uint32_t, znet::kDedicatedPlaces> pilots = {};
  std::array<DedicatedScore, znet::kDedicatedPlaces> scores = {};
  std::array<std::string, znet::kDedicatedPlaces> names;
  bool has_warned = false;  // that the last minute has begun
  bool has_told_end = false;
};
ShownScore g_shown;

bool is_same(const DedicatedScore& a, const DedicatedScore& b) {
  return a.kills == b.kills && a.suicides == b.suicides;
}

void say(float seconds, int32_t message_id) {
  if (!message_panel()) return;
  message_panel_add_for(seconds, "%s", zutl::format_message(message_id, nullptr).c_str());
}

// Empty while the name is not known: a new pilot's state can arrive before it.
std::string known_name(uint32_t pilot_id) {
  const char* name = pilot_id != 0 ? znet::player_name(pilot_id) : nullptr;
  return name != nullptr ? name : "";
}

void add_line(MultiplayerGame& game, uint32_t pilot_id) {
  const std::string name = known_name(pilot_id);
  auto player = std::make_unique<LobbyPlayer>();
  player->id = pilot_id;
  player->name = !name.empty() ? name : "Pilot";
  auto line = std::make_unique<ScoreLine>();
  line->kind = 1;  // a player's
  player->score = line.get();
  game.score_lines.push_back(std::move(line));
  game.lobby_players.push_back(std::move(player));
}

// One line for each place's pilot. Another pilot can take over a place.
void set_pilots(MultiplayerGame& game,
                const std::array<uint32_t, znet::kDedicatedPlaces>& pilots) {
  auto& players = game.lobby_players;
  auto& lines = game.score_lines;
  for (auto player = players.begin(); player != players.end();) {
    const bool has_place = std::count(pilots.begin(), pilots.end(), (*player)->id) > 0;
    if (has_place) {
      ++player;
      continue;
    }
    const ScoreLine* gone = (*player)->score;
    const auto is_gone = [gone](const auto& line) { return line.get() == gone; };
    lines.erase(std::remove_if(lines.begin(), lines.end(), is_gone), lines.end());
    player = players.erase(player);
  }
  for (uint32_t pilot_id : pilots) {
    if (pilot_id == 0) continue;
    LobbyPlayer* const player = game.lobby_player(pilot_id);
    const std::string name = known_name(pilot_id);
    if (player == nullptr) {
      add_line(game, pilot_id);
    } else if (!name.empty()) {
      player->name = name;
    }
  }
}

void show_table(const znet::DedicatedWorldState& state) {
  MultiplayerGame* game = mission_multiplayer_game();
  if (game == nullptr) return;
  std::array<uint32_t, znet::kDedicatedPlaces> pilots;
  std::array<std::string, znet::kDedicatedPlaces> names;
  for (size_t i = 0; i < pilots.size(); ++i) {
    pilots[i] = state.mechs[i].pilot_id;
    names[i] = known_name(pilots[i]);
  }
  const std::array<DedicatedScore, znet::kDedicatedPlaces>& scores = state.board.scores;
  const bool is_shown = pilots == g_shown.pilots && std::equal(scores.begin(), scores.end(),
                                                               g_shown.scores.begin(), is_same);
  if (is_shown && names == g_shown.names) return;
  g_shown.pilots = pilots;
  g_shown.names = names;
  g_shown.scores = scores;

  set_pilots(*game, pilots);
  for (size_t i = 0; i < pilots.size(); ++i) {
    if (pilots[i] == 0) continue;
    game->set_kills(pilots[i], scores[i].kills);
    game->set_deaths(pilots[i], scores[i].suicides);
  }
  program_hud_scores_refill();
  // All pilots' clients must say the same.
  std::printf("mw3: dedicated round: score");
  for (size_t i = 0; i < pilots.size(); ++i) {
    if (pilots[i] == 0) continue;
    std::printf(" %u %u %u", pilots[i], unsigned{scores[i].kills}, unsigned{scores[i].suicides});
  }
  std::printf("\n");
  std::fflush(stdout);
}

// The messages of net_mech_tick() and net_clock_in().
void show_limits(const znet::DedicatedScoreboard& board) {
  if (board.limit_reached != DedicatedLimit::kNone) {
    if (g_shown.has_told_end) return;
    g_shown.has_told_end = true;
    constexpr int32_t kTimeIsUp = 0x9aa;
    constexpr int32_t kKillsReached = 0x9ab;
    say(5.0f, board.limit_reached == DedicatedLimit::kTime ? kTimeIsUp : kKillsReached);
    return;
  }
  if (board.steps_left == znet::kNoEndInSight) return;
  const float seconds_left =
      static_cast<float>(board.steps_left) / static_cast<float>(znet::kDedicatedStepsPerSecond);
  program_net_clock(seconds_left, true);
  if (seconds_left > 60.0f || g_shown.has_warned) return;
  g_shown.has_warned = true;
  constexpr int32_t kOneMinuteLeft = 0xf0b;
  say(4.0f, kOneMinuteLeft);
}
}  // namespace

void show_dedicated_score(const znet::DedicatedWorldState& state) {
  show_table(state);
  show_limits(state.board);
}

void forget_dedicated_score() { g_shown = ShownScore{}; }

void take_final_scores(MultiplayerGame& game, const znet::DedicatedFinalScores& scores) {
  std::array<uint32_t, znet::kDedicatedPlaces> pilots;
  for (size_t i = 0; i < pilots.size(); ++i) pilots[i] = scores[i].pilot_id;
  set_pilots(game, pilots);
  for (const znet::DedicatedFinalScore& line : scores) {
    if (line.pilot_id == 0) continue;
    game.set_kills(line.pilot_id, line.score.kills);
    game.set_deaths(line.pilot_id, line.score.suicides);
  }
}

std::string dedicated_result_text(const znet::DedicatedFinalScores& scores) {
  const uint32_t winner = znet::winner_of(scores);
  if (winner == 0) return "It is a draw.";
  if (winner == znet::local_id()) return "You have won.";
  const std::string name = known_name(winner);  // empty if gone since then
  return (!name.empty() ? name : "Another pilot") + " has won.";
}

}  // namespace mech3
