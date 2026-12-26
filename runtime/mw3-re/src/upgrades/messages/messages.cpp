#include "upgrades/messages/messages.h"

namespace upgrades::messages {

const char* text(int32_t id) {
  switch (id) {
    case kGyroPause: return "Gyro pause";
    case kGyroPause + 0x100:
      return "While held, moving the controller does not aim. Recenter your hands, then let go. With GYRO AIM set to "
             "WHILE HELD, the controller aims only while this is held.";
    case kGyroWhileHeld: return "WHILE HELD";
    default: return nullptr;
  }
}

}  // namespace upgrades::messages
