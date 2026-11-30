#include "frontend/web/web_input.h"

#include <emscripten.h>

#include <cstdio>

#include "frontend/sdl/sdl_input.h"

namespace {

EM_JS(int, web_pointer_locked, (), { return document.pointerLockElement ? 1 : 0; });

SDL_Window* g_window = nullptr;
bool g_swallow_up[8] = {};  // a press dropped: its release goes too

// Relative mode asked but the browser has not granted the lock yet.
bool waiting_for_lock() {
  return g_window && SDL_GetWindowRelativeMouseMode(g_window) && !web_pointer_locked();
}

// The click that takes the lock is not the game's. (The page's pointer before the lock is no motion already:
// SDL drops a relative-mode window's absolute motion.)
bool SDLCALL filter(void*, SDL_Event* e) {
  switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
      if (!waiting_for_lock()) return true;
      if (e->button.button < 8) g_swallow_up[e->button.button] = true;
      return false;
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (e->button.button < 8 && g_swallow_up[e->button.button]) return g_swallow_up[e->button.button] = false;
      return true;
    default:
      return true;
  }
}

}  // namespace

namespace webfe {

bool pointer_locked() { return web_pointer_locked() != 0; }

void install_input_rules(SDL_Window* window) {
  g_window = window;
  SDL_SetEventFilter(filter, nullptr);
}

void PointerWatch::pass(sdlfe::SdlInput& input) {
  const bool locked = pointer_locked();
  if (locked_ && !locked && input.captured()) {
    std::printf("mw3: mouse: the browser took the pointer back: let go until a click inside\n");
    ++let_go_;
    input.let_go();
  }
  locked_ = locked;
}

}  // namespace webfe
