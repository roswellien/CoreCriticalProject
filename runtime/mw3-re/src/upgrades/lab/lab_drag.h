#pragma once
#include <cstdint>

// Ours (BT-60, issue #24; docs/mechlab.md, Dragging a number), the Upgrades page's LAB DRAG: the mech lab's armor
// numbers (the sections' left/right number controls) move by pressing on the number and dragging sideways, and by
// the mouse wheel over it. Each whole step is one press of the control's own arrow, so its limits hold.
namespace upgrades {

constexpr int32_t kLabDragPixels = 4;  // one step per this many pixels of sideways drag

struct NumberDrag {
  bool armed = false;    // pressed on the number itself
  bool moved = false;    // a step was made: the release is not a click
  int32_t anchor = 0;    // the x the last step was counted from
  int32_t wheel_z = 0;   // the wheel's position last read
  bool wheel_read = false;
};

// A press on the number: the drag starts here.
void lab_drag_press(NumberDrag& d, int32_t x);
// The steps the pointer's move to x asks for (right +, left -), the anchor moved past them.
int32_t lab_drag_steps(NumberDrag& d, int32_t x);
// The release.
void lab_drag_end(NumberDrag& d);
// The notches since the last read from the wheel's position z (up +1, down -1); the first read only takes z.
int32_t lab_wheel_steps(NumberDrag& d, int32_t z);

}  // namespace upgrades
