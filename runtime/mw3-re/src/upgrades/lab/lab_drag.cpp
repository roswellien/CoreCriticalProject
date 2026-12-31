#include "upgrades/lab/lab_drag.h"

#include "platform/list_wheel.h"

namespace upgrades {

void lab_drag_press(NumberDrag& d, int32_t x) {
  d.armed = true;
  d.moved = false;
  d.anchor = x;
}

int32_t lab_drag_steps(NumberDrag& d, int32_t x) {
  if (!d.armed) return 0;
  const int32_t n = (x - d.anchor) / kLabDragPixels;  // toward zero
  if (n == 0) return 0;
  d.anchor += n * kLabDragPixels;
  d.moved = true;
  return n;
}

void lab_drag_end(NumberDrag& d) {
  d.armed = false;
  d.moved = false;
}

int32_t lab_wheel_steps(NumberDrag& d, int32_t z) { return platform::list_wheel_notch(z, d.wheel_z, d.wheel_read); }

}  // namespace upgrades
