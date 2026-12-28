#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "gamez/znetwork/wire_bytes.h"

// The original's multiplayer rules as a dedicated server settles them (ours,
// development servers only). The server counts and decides; its pilots only show it.
namespace znet {

// "Unlimited", as the original's lobby has it in both of its lists.
constexpr uint8_t kDedicatedNoLimit = 100;

// What the hosting player picks in the original's lobby. The defaults are its own.
struct DedicatedRules {
  uint8_t kill_limit = 5;
  uint8_t minutes = 10;
  bool has_respawn = true;

  bool is_valid() const {
    const auto is_limit = [](uint8_t value) { return value >= 1 && value <= kDedicatedNoLimit; };
    return is_limit(kill_limit) && is_limit(minutes);
  }
};
constexpr size_t kDedicatedRulesBytes = 3;

struct DedicatedScore {
  uint16_t kills = 0;
  uint16_t suicides = 0;

  int total() const { return static_cast<int>(kills) - static_cast<int>(suicides); }
  int shown() const { return total() > 0 ? total() : 0; }  // in the original's score table
};
constexpr size_t kDedicatedScoreBytes = 4;

// Numbered as in the original's own message about the end (net_clock_in).
enum class DedicatedLimit : uint8_t { kNone = 0, kTime = 1, kKills = 2 };

constexpr uint32_t kNoEndInSight = 0xffffffff;

// How a round stands after a step of the server's world, by its places.
struct DedicatedScoreboard {
  std::array<DedicatedScore, 2> scores = {};
  // The limit that ends the round. The pilots play on until no step is left.
  DedicatedLimit limit_reached = DedicatedLimit::kNone;
  uint32_t steps_left = kNoEndInSight;
};
constexpr size_t kDedicatedScoreboardBytes = 2 * kDedicatedScoreBytes + 1 + 4;

// One place's line in the table after a round. No pilot id: nothing is known.
struct DedicatedFinalScore {
  uint32_t pilot_id = 0;
  DedicatedScore score;
};
using DedicatedFinalScores = std::array<DedicatedFinalScore, 2>;
constexpr size_t kDedicatedFinalScoresBytes = 2 * (4 + kDedicatedScoreBytes);

// The pilot with the highest score, 0 for a draw. A reached limit does not decide it:
// kills of the last seconds still count.
inline uint32_t winner_of(const DedicatedFinalScores& scores) {
  const auto& [first, second] = scores;
  if (first.score.shown() == second.score.shown()) return 0;
  return first.score.shown() > second.score.shown() ? first.pilot_id : second.pilot_id;
}

inline void write_rules(WireWriter* out, const DedicatedRules& rules) {
  out->u8(rules.kill_limit);
  out->u8(rules.minutes);
  out->u8(rules.has_respawn ? 1 : 0);
}

inline bool read_rules(WireReader* in, DedicatedRules* out) {
  out->kill_limit = in->u8();
  out->minutes = in->u8();
  const uint8_t respawn = in->u8();
  out->has_respawn = respawn != 0;
  return !in->bad && respawn <= 1 && out->is_valid();
}

inline void write_score(WireWriter* out, const DedicatedScore& score) {
  out->u16(score.kills);
  out->u16(score.suicides);
}

inline void read_score(WireReader* in, DedicatedScore* out) {
  out->kills = in->u16();
  out->suicides = in->u16();
}

inline void write_scoreboard(WireWriter* out, const DedicatedScoreboard& board) {
  for (const DedicatedScore& score : board.scores) write_score(out, score);
  out->u8(static_cast<uint8_t>(board.limit_reached));
  out->u32(board.steps_left);
}

inline bool read_scoreboard(WireReader* in, DedicatedScoreboard* out) {
  for (DedicatedScore& score : out->scores) read_score(in, &score);
  const uint8_t limit = in->u8();
  out->limit_reached = static_cast<DedicatedLimit>(limit);
  out->steps_left = in->u32();
  return !in->bad && limit <= static_cast<uint8_t>(DedicatedLimit::kKills);
}

inline void write_final_scores(WireWriter* out, const DedicatedFinalScores& scores) {
  for (const DedicatedFinalScore& line : scores) {
    out->u32(line.pilot_id);
    write_score(out, line.score);
  }
}

inline void read_final_scores(WireReader* in, DedicatedFinalScores* out) {
  for (DedicatedFinalScore& line : *out) {
    line.pilot_id = in->u32();
    read_score(in, &line.score);
  }
}

}  // namespace znet
