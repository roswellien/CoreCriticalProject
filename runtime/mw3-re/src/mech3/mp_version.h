#pragma once
#include <cstdint>

namespace mech3 {

// The game's version in a session's second word ([0x005e55e8]): a join to a
// host with another one is refused (0xfdd, 0xfde).
constexpr uint32_t kGameVersion = 0x28;

}  // namespace mech3
