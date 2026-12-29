#pragma once
#include <array>
#include <cstdint>

#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/mech.h"

// Ours (#1151): the other pilot's mech in a client of a dedicated round. It is the
// game's own network mech, moved, fired and hurt only by the server's states.
namespace mech3 {

struct NetMech;

class DedicatedOpponent {
 public:
  // A pilot aims at what the screen shows, and the shot counts where the server has
  // the mech when the shot gets there. So the mech is shown that much ahead. More
  // than this would be too much of a guess.
  static constexpr float kMaxSecondsAhead = 0.3f;

  // Null until the first state, and if the mech could not be made.
  NetMech* mech() const { return mech_; }

  // Shows the server's next state. `seconds_ahead` is how long a shot of this pilot
  // takes to get there and be answered. `world_step` is the state's. True when the
  // mech is destroyed by this state, but not when it was found destroyed. A mech that
  // has come back there comes back here too.
  bool show(const znet::DedicatedMechState& state, uint32_t world_step, float seconds_ahead,
            Mech* own_mech, Mech* destroyer);

  // Deletes the mech. Must come before the mission is unloaded.
  void remove();

 private:
  void begin_new_life();
  void show_shots(const znet::DedicatedMechState& state, bool may_have_missed_some);
  void show_falls(const znet::DedicatedMechState& state);

  NetMech* mech_ = nullptr;
  uint32_t last_world_step_ = 0;
  float last_yaw_ = 0;
  uint8_t last_action_ = 0;
  uint8_t last_respawns_ = 0;
  std::array<uint8_t, znet::kDedicatedMaxWeapons> last_shots_ = {};
};

}  // namespace mech3
