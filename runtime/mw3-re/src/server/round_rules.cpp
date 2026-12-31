#include "server/round_rules.h"

#include <algorithm>

namespace mw3server {

RoundRules::RoundRules(const znet::DedicatedRules& rules) : rules_(rules) {
  constexpr uint32_t kStepsPerMinute = 60 * znet::kDedicatedStepsPerSecond;
  if (rules.minutes != znet::kDedicatedNoLimit) board_.steps_left = rules.minutes * kStepsPerMinute;
}

void RoundRules::finish_step(const std::array<MechFate, znet::kDedicatedPlaces>& fates) {
  const bool has_end = board_.steps_left != znet::kNoEndInSight;
  if (has_end && board_.steps_left > 0) --board_.steps_left;
  if (board_.steps_left < kStepsAfterLimit) reach(znet::DedicatedLimit::kTime);

  // Kills still count after a limit, as in the original. Two mechs can destroy each
  // other in the same step; then both kills count.
  for (size_t i = 0; i < places_.size(); ++i) {
    Place& place = places_[i];
    const bool is_wreck = fates[i].destroyed_by != znet::kNoPlace;
    if (is_wreck && !place.is_destroyed) {
      place.is_destroyed = true;
      place.steps_destroyed = 0;
      place.steps_at_rest = 0;
      if (fates[i].destroyed_by != znet::kByServer) count_kill(i, fates[i].destroyed_by);
    }
    if (place.is_destroyed) ++place.steps_destroyed;
    if (is_wreck && fates[i].is_at_rest) ++place.steps_at_rest;
  }
}

// net_score_kill() for a game without teams.
void RoundRules::count_kill(size_t victim, size_t killer) {
  znet::DedicatedScore& score = board_.scores[killer];
  if (victim == killer) {
    ++score.suicides;
    return;
  }
  ++score.kills;
  const bool has_limit = rules_.kill_limit != znet::kDedicatedNoLimit;
  if (has_limit && score.total() >= rules_.kill_limit) reach(znet::DedicatedLimit::kKills);
}

// The first limit counts.
void RoundRules::reach(znet::DedicatedLimit limit) {
  if (board_.limit_reached != znet::DedicatedLimit::kNone) return;
  board_.limit_reached = limit;
  board_.steps_left = std::min(board_.steps_left, kStepsAfterLimit);
}

bool RoundRules::may_respawn(size_t place) const {
  const bool has_rested = places_[place].steps_at_rest > kStepsUntilRespawn;
  const bool has_waited_too_long = places_[place].steps_destroyed > kMostStepsUntilRespawn;
  return rules_.has_respawn && places_[place].is_destroyed && (has_rested || has_waited_too_long);
}

void RoundRules::note_respawn(size_t place) {
  places_[place].is_destroyed = false;
  ++places_[place].respawns;
}

void RoundRules::forget_score(size_t place) { board_.scores[place] = {}; }

}  // namespace mw3server
