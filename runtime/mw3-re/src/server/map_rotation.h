#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "mech3/dedicated_maps.h"

namespace mw3server {

std::vector<const mech3::DedicatedMap*> all_dedicated_maps();

struct RotationSettings {
  // Never empty. A map that is in here more than once is played more often.
  std::vector<const mech3::DedicatedMap*> maps = all_dedicated_maps();
  bool is_random = false;
};

// The maps that are recommended for fewer players than that, as a line for the operator.
// Empty if there are none.
std::string crowded_maps_warning(const RotationSettings& settings, size_t max_players);

// Which map the lobby's next round takes place on. Knows only the rules: the caller says
// what has become of each round.
class MapRotation {
 public:
  MapRotation(const RotationSettings& settings, uint32_t random_seed);

  const RotationSettings& settings() const { return settings_; }
  const mech3::DedicatedMap& next() const;

  // A round on this map has begun. It was next() when the round was loaded, but the operator
  // may have chosen another one since, which then remains next().
  void note_played(const mech3::DedicatedMap& map);
  // The server could not load this map, which was next(). The one after it gets its turn.
  void note_failure(const mech3::DedicatedMap& map);
  // Every map has failed since the last one that worked, and not only by a short trouble
  // of the computer. No round should start by itself any more.
  bool has_given_up() const;

  // The operator wants this one next. The map that was due follows it. This is also a new
  // chance after has_given_up().
  void choose_next(const mech3::DedicatedMap& map);
  void forget_failures();

  // From now on, leaves out the maps that are recommended for fewer players than that. If
  // none is recommended for so many, the largest ones remain. Maps that have failed do not
  // count, so that smaller ones get their turn when all others are broken.
  void fit_to(size_t player_count);

 private:
  using Maps = std::vector<const mech3::DedicatedMap*>;
  bool fits(const mech3::DedicatedMap& map) const;
  // The next one that fits. There always is one.
  Maps::const_iterator next_due() const;
  void update_least_recommended();
  void refill_if_none_fits();
  void take_out(const mech3::DedicatedMap& map);
  void refill();

  RotationSettings settings_;
  std::mt19937 random_;
  Maps due_;  // the next one last
  size_t player_count_ = 0;
  int least_recommended_ = 0;  // what a map must be recommended for to be played
  const mech3::DedicatedMap* last_played_ = nullptr;
  const mech3::DedicatedMap* chosen_ = nullptr;  // by the operator, before those
  std::set<const mech3::DedicatedMap*> failed_;
  int failures_in_a_row_ = 0;
};

}  // namespace mw3server
