// A second game in one process (ours, #1315): the program switches mods without closing, and the tests run many games.
#pragma once

namespace mech3 {

// Puts back what a new process would have. Call it after the last game's app and engine are gone, before the next start.
// The pilots, options and mounts are the caller's.
void forget_closed_game();

}  // namespace mech3
