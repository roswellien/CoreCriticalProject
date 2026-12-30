#pragma once
// Ours: the mouse and gamepads in the browser (docs/web-trial.md, Input).
// FIX (A): the page is a window, so a mission's mouse is held as in a native
// window (sdl_input.h), through the browser's pointer lock, which a browser
// grants only on the player's click or key and takes back on Escape.
#include <SDL3/SDL.h>

namespace sdlfe {
class SdlInput;
}

namespace webfe {

// The click that takes the lock is not the game's (as natively the click
// that brings the focus back).
void install_input_rules(SDL_Window* window);

bool pointer_locked();

// Each pass of the pump: a lock the browser took back (Escape, another tab)
// lets go of the mouse as the Ctrl+Alt chord does; a click inside takes it back.
class PointerWatch {
 public:
  void pass(sdlfe::SdlInput& input);
  int let_go_count() const { return let_go_; }

 private:
  bool locked_ = false;
  int let_go_ = 0;
};

}  // namespace webfe
