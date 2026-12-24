#pragma once
#include <cstdint>

// Ours (BT-167; docs/controls.md, "Ours: GYRO PAUSE"): texts the rebuild adds, looked up before Mech3Msg.dll's. Their
// ids start at 0x10000; the dll's highest is 0xadf1 (1.0, 1.2 and Pirate's Moon alike), so no id is both.
namespace upgrades::messages {

constexpr int32_t kFirst = 0x10000;
constexpr int32_t kGyroPause = 0x10000;      // the controls screen's name; its description is +0x100 (0x0042c4e0)
constexpr int32_t kGyroWhileHeld = 0x10001;  // GYRO AIM's third value

const char* text(int32_t id);  // null for an id that is not ours

}  // namespace upgrades::messages
