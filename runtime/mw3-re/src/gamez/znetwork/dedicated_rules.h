#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "gamez/znetwork/wire_bytes.h"

// The original's multiplayer rules as a dedicated server settles them (ours,
// development servers only). The server counts and decides; its pilots only show it.
namespace znet {

// The most pilots in a round, as many as the original's maps have start points. A
// server uses as many of these places as its settings allow. A place without a pilot
// has the pilot id 0, and can lie between two others.
constexpr size_t kDedicatedPlaces = 16;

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
  std::array<DedicatedScore, kDedicatedPlaces> scores = {};
  // The limit that ends the round. The pilots play on until no step is left.
  DedicatedLimit limit_reached = DedicatedLimit::kNone;
  uint32_t steps_left = kNoEndInSight;
};
constexpr size_t kMostDedicatedScoreboardBytes = kDedicatedPlaces * kDedicatedScoreBytes + 1 + 4;

// Which places have a pilot, bit 0 for the first one. Messages only carry those.
using DedicatedPlaceMask = uint16_t;
static_assert(kDedicatedPlaces <= 8 * sizeof(DedicatedPlaceMask));
inline bool has_place(DedicatedPlaceMask mask, size_t place) { return (mask >> place & 1) != 0; }

// The pilots' ids by place.
using DedicatedPilotIds = std::array<uint32_t, kDedicatedPlaces>;

inline void write_pilot_ids(WireWriter* out, const DedicatedPilotIds& ids) {
  DedicatedPlaceMask places = 0;
  for (size_t place = 0; place < ids.size(); ++place) {
    if (ids[place] != 0) places = static_cast<DedicatedPlaceMask>(places | 1u << place);
  }
  out->u16(places);
  for (uint32_t pilot_id : ids) {
    if (pilot_id != 0) out->u32(pilot_id);
  }
}

// False unless all of them are there and different.
inline bool read_pilot_ids(WireReader* in, DedicatedPilotIds* out) {
  *out = {};
  const DedicatedPlaceMask places = in->u16();
  for (size_t place = 0; place < out->size(); ++place) {
    if (!has_place(places, place)) continue;
    const uint32_t pilot_id = in->u32();
    const bool is_new = std::find(out->begin(), out->end(), pilot_id) == out->end();
    if (in->bad || pilot_id == 0 || !is_new) return false;
    (*out)[place] = pilot_id;
  }
  return !in->bad;
}

// One place's line in the table after a round. No pilot id: nothing is known.
struct DedicatedFinalScore {
  uint32_t pilot_id = 0;
  DedicatedScore score;
};
using DedicatedFinalScores = std::array<DedicatedFinalScore, kDedicatedPlaces>;
constexpr size_t kMostDedicatedFinalScoresBytes = 1 + kDedicatedPlaces * (4 + kDedicatedScoreBytes);

// The pilot with the highest score, 0 for a draw: several have it. A reached limit does
// not decide it, because kills of the last seconds still count.
inline uint32_t winner_of(const DedicatedFinalScores& scores) {
  const DedicatedFinalScore* best = nullptr;
  bool is_draw = false;
  for (const DedicatedFinalScore& line : scores) {
    if (line.pilot_id == 0) continue;
    const bool is_better = best == nullptr || line.score.shown() > best->score.shown();
    if (is_better) {
      best = &line;
      is_draw = false;
    } else if (line.score.shown() == best->score.shown()) {
      is_draw = true;
    }
  }
  return best == nullptr || is_draw ? 0 : best->pilot_id;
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

inline void write_scoreboard(WireWriter* out, const DedicatedScoreboard& board,
                             DedicatedPlaceMask places) {
  for (size_t place = 0; place < board.scores.size(); ++place) {
    if (has_place(places, place)) write_score(out, board.scores[place]);
  }
  out->u8(static_cast<uint8_t>(board.limit_reached));
  out->u32(board.steps_left);
}

inline bool read_scoreboard(WireReader* in, DedicatedScoreboard* out, DedicatedPlaceMask places) {
  out->scores = {};
  for (size_t place = 0; place < out->scores.size(); ++place) {
    if (has_place(places, place)) read_score(in, &out->scores[place]);
  }
  const uint8_t limit = in->u8();
  out->limit_reached = static_cast<DedicatedLimit>(limit);
  out->steps_left = in->u32();
  return !in->bad && limit <= static_cast<uint8_t>(DedicatedLimit::kKills);
}

// Only the lines with a pilot, which then follow each other.
inline void write_final_scores(WireWriter* out, const DedicatedFinalScores& scores) {
  const auto has_pilot = [](const DedicatedFinalScore& line) { return line.pilot_id != 0; };
  out->u8(static_cast<uint8_t>(std::count_if(scores.begin(), scores.end(), has_pilot)));
  for (const DedicatedFinalScore& line : scores) {
    if (!has_pilot(line)) continue;
    out->u32(line.pilot_id);
    write_score(out, line.score);
  }
}

inline bool read_final_scores(WireReader* in, DedicatedFinalScores* out) {
  *out = {};
  const size_t count = in->u8();
  if (count > out->size()) return false;
  for (size_t i = 0; i < count; ++i) {
    DedicatedFinalScore& line = (*out)[i];
    line.pilot_id = in->u32();
    read_score(in, &line.score);
    if (line.pilot_id == 0) return false;
  }
  return !in->bad;
}

}  // namespace znet
