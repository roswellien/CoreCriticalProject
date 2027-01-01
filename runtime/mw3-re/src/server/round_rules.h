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
  // "More than 7.1 seconds" after the wreck has come to rest (mech_dead.cpp). Until
  // then the mech's last effects still use its old model, so it must not come back
  // sooner.
  static constexpr uint32_t kStepsUntilRespawn = 71 * znet::kDedicatedStepsPerSecond / 10 + 1;
  // Ours: counted from the kill, for a wreck that never comes to rest. The original's
  // landing (Mech::ground_step) can put a mech that is destroyed in the middle of a
  // knockdown back on its feet, and its pilot would wait for ever. Far longer than any
  // fall and the time above together.
  static constexpr uint32_t kMostStepsUntilRespawn = 20 * znet::kDedicatedStepsPerSecond;
  // Between reaching a limit and the way back to the lobby.
  static constexpr uint32_t kStepsAfterLimit = 3 * znet::kDedicatedStepsPerSecond;

  explicit RoundRules(const znet::DedicatedRules& rules);

  // A place's mech after a step of the world.
  struct MechFate {
    // The place whose mech has destroyed it, kByServer, or kNoPlace. Its own: a suicide.
    uint8_t destroyed_by = znet::kNoPlace;
    bool is_at_rest = false;  // destroyed, and the wreck has finished its fall
  };
  void finish_step(const std::array<MechFate, znet::kDedicatedPlaces>& fates);

  // Whether the place's mech has been destroyed and has waited long enough.
  bool may_respawn(size_t place) const;
  void note_respawn(size_t place);
  // How often the place's mech has come back, modulo 256.
  uint8_t respawns(size_t place) const { return places_[place].respawns; }

  // The place's pilot has left, or a new one has it. The others' scores stay.
  void forget_score(size_t place);

  const znet::DedicatedScoreboard& board() const { return board_; }

 private:
  struct Place {
    bool is_destroyed = false;
    uint32_t steps_destroyed = 0;
    uint32_t steps_at_rest = 0;
    uint8_t respawns = 0;
  };

  void count_kill(size_t victim, size_t killer);
  void reach(znet::DedicatedLimit limit);

  znet::DedicatedRules rules_;
  std::array<Place, znet::kDedicatedPlaces> places_;
  znet::DedicatedScoreboard board_;
};

}  // namespace mw3server
