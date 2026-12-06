#pragma once
// Ours, not original code (sdl_restart.h, log_start.h): a restarted start's
// wait for the process it comes from. On Windows restart_into starts the new
// process and then ends the old one; its run is over by then (main closed
// it), so an old process still there after the wait is stuck in its own exit
// and is closed here: a restart never leaves two games running (playtest,
// 2026-12-04: two copies running side by side after a MODS restart). The
// old process is closed with kStartedAgainExit, the code it would have ended
// with, so a launcher watching it still follows the game to this process.
#include <string>

namespace sdlfe {

struct RestartParent {
  enum Outcome {
    kGone,           // no such process when looked for: it had ended
    kEnded,          // it ended within the wait
    kClosed,         // still there after the wait: closed here
    kNotOurs,        // the id now names another program, or one started after this: left alone
    kCouldNotClose,  // still there after the wait, and closing it failed (or it stayed after being closed)
    kCouldNotOpen,   // it could not be opened, so not told apart from one that had ended: not waited for
  };
  Outcome outcome = kGone;
  unsigned long waited_ms = 0;  // how long the wait took
  unsigned long error = 0;      // kCouldNotClose, kCouldNotOpen: the system's error code (0: closed but still there)
  std::string words() const;    // for the log line
};

// Waits up to `wait_ms` for process `pid` to end, then closes it if it still runs this same program file and
// was started before this process. A pid of 0 or this process's own id returns at once
// (kGone / kNotOurs) without opening anything: a malformed MW3_RESTARTED_FROM must
// never make the process close itself.
// Elsewhere than Windows the restart is an exec (one process): kGone.
RestartParent restart_wait_parent(unsigned long pid, unsigned long wait_ms);

}  // namespace sdlfe
