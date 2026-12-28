#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "gamez/znetwork/dedicated_motion.h"
#include "gamez/znetwork/dedicated_rules.h"

namespace mw3server {

// Counts the kills of a free-for-all round, keeps its clock, and says when a
// destroyed mech comes back and when the round is over. The rules are the
// original's (mech_net.cpp and mech_dead.cpp); there, the hosting player's game has
// this job. Counted in steps of the world, of which there are 30 a second.
class RoundRules {
 public:
  // "More than 7.1 seconds" after the death (mech_dead.cpp). Until then the mech's
  // last effects still use its old model, so it must not come back sooner.
  static constexpr uint32_t kStepsUntilRespawn = 71 * znet::kDedicatedStepsPerSecond / 10 + 1;
  // Between reaching a limit and the way back to the lobby.
  static constexpr uint32_t kStepsAfterLimit = 3 * znet::kDedicatedStepsPerSecond;

  explicit RoundRules(const znet::DedicatedRules& rules);

  // After each step of the world: for each place, the place whose mech has
  // destroyed its mech, or kNoPlace while it stands. Its own: a suicide.
  void finish_step(const std::array<uint8_t, znet::kDedicatedPlaces>& destroyed_by);

  // Whether the place's mech is destroyed and has waited long enough.
  bool may_respawn(size_t place) const;
  void note_respawn(size_t place);
  // How often the place's mech has come back, modulo 256.
  uint8_t respawns(size_t place) const { return places_[place].respawns; }

  // A new pilot has the place. The other one's score stays.
  void forget_score(size_t place);

  const znet::DedicatedScoreboard& board() const { return board_; }

 private:
  struct Place {
    bool is_destroyed = false;
    uint32_t steps_destroyed = 0;
    uint8_t respawns = 0;
  };

  void count_kill(size_t victim, size_t killer);
  void reach(znet::DedicatedLimit limit);

  znet::DedicatedRules rules_;
  std::array<Place, znet::kDedicatedPlaces> places_;
  znet::DedicatedScoreboard board_;
};

}  // namespace mw3server
