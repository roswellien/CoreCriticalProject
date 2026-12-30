// zInput's start, stop and the devices' bookkeeping (zin_init.cpp, docs/input.md).
#include <cstdio>

#include "gamez/zerror/zerr.h"
#include "gamez/zinput/zinput.h"

namespace zin {

namespace {
State g_state;
Host g_default_host;
platform::Input* g_di = nullptr;

// Ours (#485): the drawn frame's input (DrawnFrameInput). The presses (1) and
// releases (4) each of the frame's polls left, by key, by mouse button (left,
// right, middle) and by joystick button (1..16, every button joy_button can read
// with FIX (B); the original reads 1..10, joy_last_button).
constexpr int kMouseButtons = 3;
constexpr int kFrameJoyButtons = kJoyButtons - 1;
constexpr uint32_t kEdges = kPressed | kReleased;
struct FrameEdges {
  int polls = 0;
  uint8_t keys[kKeys] = {};
  uint8_t mouse[kMouseButtons] = {};
  uint8_t joy[kFrameJoyButtons] = {};
};
FrameEdges g_frame;
// The polled states a DrawnFrameInput replaced, and the views it wrote.
struct SavedInput {
  uint32_t keys[kKeys] = {}, key_views[kKeys] = {};
  uint32_t mouse[kMouseButtons] = {}, mouse_views[kMouseButtons] = {};
  uint8_t joy_now[kFrameJoyButtons] = {}, joy_before[kFrameJoyButtons] = {};
  uint8_t joy_now_view[kFrameJoyButtons] = {}, joy_before_view[kFrameJoyButtons] = {};
};
SavedInput g_saved;

uint32_t* mouse_slot(State& s, int i) {
  if (i == 0) return &s.mouse.left;
  if (i == 1) return &s.mouse.right;
  return &s.mouse.middle;
}

uint8_t edges_of(uint32_t state) { return static_cast<uint8_t>(state & kEdges); }

void keep_frame_edges() {
  State& s = g_state;
  ++g_frame.polls;
  for (int k = 0; k < kKeys; ++k) g_frame.keys[k] |= edges_of(s.keys[k].state);
  for (int i = 0; i < kMouseButtons; ++i) g_frame.mouse[i] |= edges_of(*mouse_slot(s, i));
  for (int i = 0; i < kFrameJoyButtons; ++i) g_frame.joy[i] |= edges_of(joy_button(i + 1));
}

// One button's state as a single poll for the whole frame would leave it: the
// last poll's with every edge of the frame's polls added; with no poll, the
// last poll's aged as the next would age it (a release gone, a press held).
uint32_t frame_view(uint32_t polled, uint8_t edges) {
  if (g_frame.polls > 0) return polled | edges;
  if (polled & kReleased) return 0;
  return (polled & (kPressed | kHeld)) ? kHeld : 0;
}
}  // namespace

Host* g_host = &g_default_host;

State& state() { return g_state; }

// Mech3.exe 1.2 @ 0x0051af90
void saved_maps_free() { g_state.stack.clear(); }

void reset_state() {
  g_state.~State();
  new (&g_state) State();
}

void set_input(platform::Input* di) { g_di = di; }
void set_host(Host* host) { g_host = host ? host : &g_default_host; }

// Mech3.exe 1.2 @ 0x0051b0a0
// FIX (A): DirectInputCreateA(instance, 0x500) is the platform's input.
int32_t start(uint32_t window, uint32_t) {
  State& s = g_state;
  if (s.window != 0) return 1;
  s.window = 0;
  s.kbd_flags = s.joy_flags = s.mouse_flags = 0;
  s.kbd_users = s.joy_users = s.mouse_users = 0;
  s.joy_wanted = 0, s.joy_arrived = false;  // ours (FIX (B), poll)
  s.di = g_di;
  if (!s.di) {
    report(static_cast<int32_t>(0x80004005), "C:\\zipper\\GameZMech3\\zInput\\zin_init.cpp", 0x96);
    return -1;
  }
  s.window = window;
  s.kbd_flags = kbd_init() == 0 ? 1 : 0;
  s.mouse_flags = mouse_init() != 0 ? 1 : 0;
  s.joy_flags = joy_init(window) != 0 ? 1 : 0;
  kbd_use();
  mouse_use();
  joy_use();
  s.started = 1;
  return 0;
}

// Mech3.exe 1.2 @ 0x0051b170
int32_t stop() {
  State& s = g_state;
  if (s.window == 0) return 1;
  joy_close();
  kbd_close();
  mouse_close();
  s.di = nullptr;  // IDirectInput::Release
  s.window = 0;
  s.started = 0;
  return 0;
}

// Mech3.exe 1.2 @ 0x0051b1c0
void reset() {
  kbd_reset();
  joy_reset();
  mouse_reset();
}

// Mech3.exe 1.2 @ 0x0051b1d0, 0x0051b1e0, 0x0051b1f0
uint32_t mouse_not_suspended() { return (~g_state.mouse_flags & 2) >> 1; }
uint32_t joy_not_suspended() { return (~g_state.joy_flags & 2) >> 1; }
uint32_t kbd_not_suspended() { return (~g_state.kbd_flags & 2) >> 1; }

// Mech3.exe 1.2 @ 0x0051b050
// The window lost the focus (zGameApp's deactivate): each device marked
// suspended. Nothing is unacquired here; DirectInput takes a foreground
// device away by itself.
void suspend() {
  if (joy_not_suspended()) g_state.joy_flags |= 2;      // 0x0051b270
  if (mouse_not_suspended()) g_state.mouse_flags |= 2;  // 0x0051b260
  if (kbd_not_suspended()) g_state.kbd_flags |= 2;      // 0x0051b280
}

// Mech3.exe 1.2 @ 0x0051b080
// Back in the foreground: each suspended device's state cleared
// (0x0051b220 joystick, 0x0051b240 keyboard, 0x0051b200 mouse).
void resume() {
  State& s = g_state;
  if (s.window == 0) return;
  if (s.joy_flags & 2) joy_reset();
  s.joy_flags &= 0xfd;
  if (s.kbd_flags & 2) kbd_reset();
  s.kbd_flags &= 0xfd;
  if (s.mouse_flags & 2) mouse_reset();
  s.mouse_flags &= 0xfd;
}

// Mech3.exe 1.2 @ 0x0051b290
// Use counts: a device is read by poll() only while someone uses it; the
// first user clears its state. The keyboard is never let go.
uint32_t kbd_use() {
  State& s = g_state;
  if (s.kbd_flags & 1) {
    if (s.kbd_users == 0) kbd_reset();
    ++s.kbd_users;
  }
  return s.kbd_users;
}

// Mech3.exe 1.2 @ 0x0051b2c0
uint32_t joy_use() {
  State& s = g_state;
  if (s.joy_flags & 1) {
    if (s.joy_users == 0) joy_reset();
    ++s.joy_users;
  } else if (zfix::options().fixed) {
    ++s.joy_wanted;  // FIX (B): its user once a stick is plugged in (poll)
  }
  return s.joy_users;
}

// Mech3.exe 1.2 @ 0x0051b2f0
uint32_t joy_unuse() {
  if (!(g_state.joy_flags & 1) && g_state.joy_wanted != 0) --g_state.joy_wanted;  // FIX (B)
  if (g_state.joy_users != 0) --g_state.joy_users;
  return g_state.joy_users;
}

// Mech3.exe 1.2 @ 0x0051b310
uint32_t mouse_use() {
  State& s = g_state;
  if (s.mouse_flags & 1) {
    if (s.mouse_users == 0) mouse_reset();
    ++s.mouse_users;
  }
  return s.mouse_users;
}

// Mech3.exe 1.2 @ 0x0051b340
uint32_t mouse_unuse() {
  if (g_state.mouse_users != 0) --g_state.mouse_users;
  return g_state.mouse_users;
}

bool joy_take_arrival() {
  const bool a = g_state.joy_arrived;
  g_state.joy_arrived = false;
  return a;
}

// Mech3.exe 1.2 @ 0x0051b360
// A device is read when present, not suspended (flags exactly 1) and used.
void poll(bool callbacks) {
  State& s = g_state;
  // FIX (B): the original opens the stick only in start(); one plugged in
  // later is opened here, with the users it would have had (input.md section 4).
  if (zfix::options().fixed && s.started && !(s.joy_flags & 1) && s.di && s.di->joystick_arrived() &&
      joy_init(s.window) != 0) {
    s.joy_flags |= 1;
    s.joy_users = s.joy_wanted, s.joy_wanted = 0;
    joy_reset();
    s.joy_arrived = true;
  }
  CmdMap* poll_map = s.map;
  const bool commands_enabled = poll_map && poll_map->enabled;
  const bool text_entry = s.char_callback != nullptr;
  if (s.di) s.di->begin_poll(text_entry, commands_enabled);
  if (s.mouse_flags == 1 && s.mouse_users != 0) mouse_poll(callbacks);
  if (s.joy_flags == 1 && s.joy_users != 0) joy_read(callbacks);
  if (s.kbd_flags == 1 && s.kbd_users != 0) kbd_read(callbacks);
  keep_frame_edges();  // ours (#485)
  // An input callback can close a map or open text entry. Remaining edges
  // belong to the context in which the snapshot was taken.
  if (!callbacks || !commands_enabled || text_entry) return;
  // A device callback above may have popped and freed poll_map.
  if (s.map != poll_map) return;
  // The extra commands past the saved map (zinput.h, #693) are read here too.
  const auto all_commands = static_cast<int32_t>(poll_map->callbacks.size());
  for (int32_t cmd = 0; s.map == poll_map && cmd < all_commands; ++cmd) {
    if (!s.di || !s.map->enabled || s.char_callback) break;
    const auto callback = s.map->callbacks[cmd];
    if (callback && s.di->extended_command_pressed(cmd)) callback(cmd);
  }
}

void frame_input_begin() { g_frame = FrameEdges{}; }

DrawnFrameInput::DrawnFrameInput() {
  State& s = g_state;
  SavedInput& v = g_saved;
  for (int k = 0; k < kKeys; ++k) {
    v.keys[k] = s.keys[k].state;
    s.keys[k].state = v.key_views[k] = frame_view(v.keys[k], g_frame.keys[k]);
  }
  for (int i = 0; i < kMouseButtons; ++i) {
    v.mouse[i] = *mouse_slot(s, i);
    *mouse_slot(s, i) = v.mouse_views[i] = frame_view(v.mouse[i], g_frame.mouse[i]);
  }
  // A joystick button's state is worked out from this read and the one before
  // (joy_button), so the view is set as the pair that gives it.
  for (int i = 0; i < kFrameJoyButtons; ++i) {
    v.joy_now[i] = s.joy.buttons[i];
    v.joy_before[i] = s.joy_prev.buttons[i];
    const uint32_t view = frame_view(joy_button(i + 1), g_frame.joy[i]);
    const bool now = (view & kPressed) || (!(view & kReleased) && (view & kHeld));
    const bool before = !(view & kPressed) && (view & (kHeld | kReleased));
    s.joy.buttons[i] = v.joy_now_view[i] = now ? 0x80 : 0;
    s.joy_prev.buttons[i] = v.joy_before_view[i] = before ? 0x80 : 0;
  }
}

DrawnFrameInput::~DrawnFrameInput() {
  State& s = g_state;
  const SavedInput& v = g_saved;
  for (int k = 0; k < kKeys; ++k)
    if (s.keys[k].state == v.key_views[k]) s.keys[k].state = v.keys[k];
  for (int i = 0; i < kMouseButtons; ++i)
    if (*mouse_slot(s, i) == v.mouse_views[i]) *mouse_slot(s, i) = v.mouse[i];
  for (int i = 0; i < kFrameJoyButtons; ++i) {
    if (s.joy.buttons[i] == v.joy_now_view[i]) s.joy.buttons[i] = v.joy_now[i];
    if (s.joy_prev.buttons[i] == v.joy_before_view[i]) s.joy_prev.buttons[i] = v.joy_before[i];
  }
}

// Mech3.exe 1.2 @ 0x0051ddc0
// The DirectInput error's name to the error report (empty in the release
// build, game-loop.md).
uint32_t report(int32_t hr, const char* file, int32_t line) {
  static const struct {
    uint32_t hr;
    const char* name;
  } kNames[] = {
      {0x80040110, "DIERR_NOAGGREGATION"}, {0x80004001, "DIERR_UNSUPPORTED"},
      {0x80004002, "DIERR_NOINTERFACE"},   {0x80004005, "DIERR_GENERIC"},
      {0x80070002, "DIERR_OBJECTNOTFOUND"}, {0x80040154, "DIERR_DEVICENOTREG"},
      {0x8007000c, "DIERR_NOTACQUIRED"},   {0x80070005, "DIERR_READONLY"},
      {0x80070015, "DIERR_NOTINITIALIZED"}, {0x8007000e, "DIERR_OUTOFMEMORY"},
      {0x80070057, "DIERR_INVALIDPARAM"},  {0x8007001e, "DIERR_INPUTLOST"},
      {0x800700aa, "DIERR_ACQUIRED"},      {0x80070077, "DIERR_BADDRIVERVER"},
      {0x80070481, "DIERR_BETADIRECTINPUTVERSION"}, {0x8007047e, "DIERR_OLDDIRECTINPUTVERSION"},
      {0x800704df, "DIERR_ALREADYINITIALIZED"},
  };
  if (hr == 0) return 1;
  const char* name = "Unknown Error";
  for (const auto& n : kNames)
    if (n.hr == static_cast<uint32_t>(hr)) name = n.name;
  zerr::report(0x800, file, line, name);
  return 0;
}

}  // namespace zin
