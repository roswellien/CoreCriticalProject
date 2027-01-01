#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "gamez/znetwork/dedicated_loadout.h"
#include "gamez/znetwork/dedicated_motion.h"
#include "mech3/mech.h"
#include "mech3/mech_config.h"

// Ours (#1151): another pilot's mech in a client of a dedicated round. It is the
// game's own network mech, moved, fired and hurt only by the server's states.
namespace mech3 {

struct NetMech;

class DedicatedOpponent {
 public:
  // A pilot aims at what the screen shows, and the shot counts where the server has
  // the mech when the shot gets there. So the mech is shown that much ahead. More
  // than this would be too much of a guess.
  static constexpr float kMaxSecondsAhead = 0.3f;

  // Null until the server has told which mech it is, and if that could not be made.
  NetMech* mech() const { return mech_; }
  // Whose place it is: 0 while it is empty.
  uint32_t pilot_id() const { return pilot_id_; }

  // Shows the server's next state. `seconds_ahead` is how long a shot of this pilot
  // takes to get there and be answered. `world_step` is the state's. `lock_pilot` is the
  // one whose mech its missiles are locked onto, 0 for none. True when the mech is
  // destroyed by this state, but not when it was found destroyed. A mech that has come
  // back there comes back here too.
  bool show(const znet::DedicatedMechState& state, uint32_t world_step, float seconds_ahead,
            uint32_t lock_pilot, Mech* destroyer);

  // The place has this pilot now, or nobody (0). Says so if the last one has left.
  void set_pilot(uint32_t pilot_id);

  // Deletes the mech. Must come before the mission is unloaded.
  void remove();

 private:
  // The mech of this life's pilot. False if it is not known yet or could not be made.
  bool begin_life(uint32_t pilot_id);
  void show_shots(const znet::DedicatedMechState& state, uint32_t lock_pilot,
                  bool may_have_missed_some);
  void show_falls(const znet::DedicatedMechState& state);

  NetMech* mech_ = nullptr;
  uint32_t pilot_id_ = 0;
  std::string pilot_name_;  // kept, because the network forgets it when the pilot leaves
  znet::DedicatedLoadout loadout_;
  std::unique_ptr<Config> own_config_;  // of a mech that is not one of the game's own
  uint32_t last_world_step_ = 0;
  float last_yaw_ = 0;
  uint8_t last_action_ = 0;
  uint8_t last_respawns_ = 0;
  std::array<uint8_t, znet::kDedicatedMaxWeapons> last_shots_ = {};
};

}  // namespace mech3
