#pragma once
#include <cstdint>

// Ours (#751): the player's own torso and cockpit view drawn without the delay
// the fixed 1/30 s step (#485) adds.
//
// A drawn frame blends the last two steps, so it shows where the torso and the
// view were a step (33 ms) ago, and the mouse waits up to another step to be
// read. With the live view a frame shows the newest step moving on toward the
// next one, with the mouse as read so far. The next step is worked out with the
// step's own math (live_view_math.h).
//
// Only the player's own aiming is shown sooner. The mech's weight is the
// original's and stays: how the torso and the view ease, their limits, and how
// the view follows the mech's turning, steps, recoil and shake. All it changes
// is put back after the draw (zcls::interp::hold and restore), so no step ever
// sees it.
namespace mech3 {

// On unless --no-live-view or mw3.cfg's liveview=0.
void live_view_set_enabled(bool on);
bool live_view_enabled();
// A mission's start or a return from the pause menu: the last steps don't count.
void live_view_reset();
// After each step, once zcls::interp has recorded it.
void live_view_after_step();
// Before a frame is drawn, between zcls::interp::apply and restore. `alpha` is
// how far the frame is from the newest step to the next, 0 to 1.
void live_view_place(float alpha);
// Whether live_view_place moved this frame's torso; if not, it is the blend's.
bool live_view_placed();
uint64_t live_view_frames_placed(); // since the program started, for the tests

} // namespace mech3
