#pragma once
#include <cstdint>

// One of the game's own mechs, for a pilot of a dedicated round. In a file of its own
// because the mech's headers and the app's cannot be included together (their Handles
// differ).
namespace mech3 {

struct DedicatedMechChoice {
  int32_t roster = 9;   // the chassis, by its number in the game's list: the Mad Cat
  int32_t variant = 0;  // which of the chassis' stock variants, in the game's own order

  bool operator==(const DedicatedMechChoice& other) const {
    return roster == other.roster && variant == other.variant;
  }
};

}  // namespace mech3
