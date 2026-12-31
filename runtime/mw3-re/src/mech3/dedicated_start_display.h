#pragma once
#include <cstdint>

#include "gamez/znetwork/dedicated_lobby.h"
#include "gamez/ztwod/twod.h"

// Ours (#1151): the time until a dedicated server's round begins, as one line of text.
// Its last seconds are larger, red and with a sound. Both the lobby and the MechLab,
// which a pilot can be in meanwhile, show it.
namespace mech3 {

class DedicatedStartDisplay {
 public:
  // Where the line begins, in the 640x480 screen.
  void load(int32_t x, int32_t y);
  void hide();
  void update(const znet::DedicatedLobbyState& state);
  uint32_t warned_second() const { return warned_second_; }

  // One of them is shown at a time. Whoever has this display also draws them.
  ztwod::Text line, warning;

 private:
  uint32_t warned_second_ = 0;  // the last one that had its sound, 0 none
};

}  // namespace mech3
