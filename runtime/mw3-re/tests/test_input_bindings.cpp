#include "check.h"
#include "frontend/sdl/sdl_input.h"
#include "platform/pointer_hands_off.h"
#include "platform/sha256.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>

namespace {
using platform::Input;
using sdlfe::SdlInput;
namespace fs = std::filesystem;

std::string fixture(const char* name, const char* contents) {
  const auto path = fs::path(MW3_TEST_TMP) / name;
  std::ofstream file(path, std::ios::binary);
  file << contents;
  EXPECT(file.good());
  return path.generic_string();
}

void acquire(SdlInput& input, Input::Device device) {
  EXPECT(input.open(device));
  EXPECT(input.acquire(device) == 0);
}

void button(SdlInput& input, Uint8 id, bool down) {
  SDL_Event event{};
  event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
  event.button.button = id;
  input.on_event(event);
}

void key(SdlInput& input, SDL_Scancode scan, bool down, SDL_Keymod mod = SDL_KMOD_NONE,
         bool repeat = false) {
  SDL_Event event{};
  event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  event.key.scancode = scan;
  event.key.mod = mod;
  event.key.repeat = repeat;
  input.on_event(event);
}

void wheel(SdlInput& input, float y) {
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_WHEEL;
  event.wheel.y = y;
  input.on_event(event);
}

platform::MouseState poll(SdlInput& input, bool text = false, bool commands = true) {
  input.begin_poll(text, commands);
  platform::MouseState mouse{};
  EXPECT(input.mouse_state(&mouse) == 0);
  return mouse;
}

// A controller profile naming this virtual pad, so SdlInput takes it over any
// real device plugged in; its South button sends south_command (0 none).
std::string virtual_pad_profile(SDL_JoystickID id, SDL_Gamepad* pad, const char* name,
                                int south_command) {
  std::string identity;
  constexpr char hex[] = "0123456789ABCDEF";
  for (uint8_t byte : SDL_GetGamepadGUIDForID(id).data) {
    identity.push_back(hex[byte >> 4]);
    identity.push_back(hex[byte & 15]);
  }
  const char* serial = SDL_GetGamepadSerial(pad);
  const char* path = SDL_GetGamepadPath(pad);
  const std::string serial_text = serial ? serial : "";
  const std::string path_text = path ? path : "";
  identity += ":" + (serial_text.empty() ? path_text : serial_text);
  if (serial_text.empty() && path_text.empty()) identity += ":session:" + std::to_string(id);
  platform::integrity::Sha256 digest;
  digest.update(identity.data(), identity.size());
  const auto profile = fs::path(MW3_TEST_TMP) / name;
  std::ofstream file(profile);
  file << "CC_MW3_CONTROLLER_V1\n" << digest.hex() << '\n';
  for (int i = 0; i < 6; ++i) file << (i < 4 ? "-32768" : "0") << " 0 32767 0 1 0\n";
  for (int i = 0; i < 26; ++i) file << (i == SDL_GAMEPAD_BUTTON_SOUTH ? south_command : 0) << ' ';
  file << "\n0 0\n1 0 2 3\n-1 1 1 1\n0.25\n";
  EXPECT(file.good());
  return profile.generic_string();
}
}  // namespace

// Ours (#781): replacing bindings replaces both hotkeys, without changing input dispatch.
TEST(extended_sdl_photo_hotkeys_follow_config_replacement) {
  SdlInput input;
  auto hotkeys_are = [&](unsigned photo_scan, unsigned photo_modifiers,
                         unsigned screenshot_scan, unsigned screenshot_modifiers) {
    const SdlInput& read_only = input;
    const auto& hotkeys = read_only.photo_hotkeys();
    return hotkeys.photo.scan == photo_scan && hotkeys.photo.mods == photo_modifiers &&
           hotkeys.screenshot.scan == screenshot_scan && hotkeys.screenshot.mods == screenshot_modifiers;
  };
  EXPECT(hotkeys_are(0x57, 0, 0x43, 0));
  size_t count = 99;
  EXPECT(input.set_input_bindings(fixture("photo-custom.txt", "CC_MW3_INPUT_V1\n"
      "HOTKEY PHOTO 2 K:58\nHOTKEY SCREENSHOT 4 K:3B\n"), &count));
  EXPECT(count == 0 && hotkeys_are(0x58, 2, 0x3b, 4));
  for (int command = 0; command < 171; ++command)
    EXPECT(!input.command_has_extended_binding(command));

  EXPECT(input.set_input_bindings(fixture("photo-only.txt",
      "CC_MW3_INPUT_V1\nHOTKEY PHOTO 1 K:3C\n"), &count));
  EXPECT(count == 0 && hotkeys_are(0x3c, 1, 0x43, 0));
  EXPECT(input.set_input_bindings(fixture("screenshot-only.txt",
      "CC_MW3_INPUT_V1\nHOTKEY SCREENSHOT 7 K:58\n"), &count));
  EXPECT(count == 0 && hotkeys_are(0x57, 0, 0x58, 7));
  try {
    input.set_input_bindings(fixture("photo-invalid.txt",
        "CC_MW3_INPUT_V1\nHOTKEY PHOTO 0 K:58\nHOTKEY PHOTO 0 K:3B\n"), &count);
    EXPECT(false);
  } catch (const std::runtime_error&) {
    EXPECT(count == 0 && hotkeys_are(0x57, 0, 0x58, 7));
  }
  EXPECT(input.set_input_bindings(fixture("photo-old.txt", "CC_MW3_INPUT_V1\nMOUSE 61 6\n"), &count));
  EXPECT(count == 1 && hotkeys_are(0x57, 0, 0x43, 0));
  EXPECT(input.command_has_extended_binding(61));
  EXPECT(input.set_input_bindings(fixture("photo-empty.txt", "CC_MW3_INPUT_V1\n"), &count));
  EXPECT(count == 0 && hotkeys_are(0x57, 0, 0x43, 0));
  EXPECT(!input.command_has_extended_binding(61));

  // Loading settings alone must not consume the current F9/F11 keyboard events.
  acquire(input, Input::kKeyboard);
  for (const auto scan : {SDL_SCANCODE_F9, SDL_SCANCODE_F11}) {
    key(input, scan, true);
    key(input, scan, false);
  }
  input.begin_poll(false, true);
  platform::KeyEvent events[4]{};
  uint32_t event_count = 4;
  EXPECT(input.keyboard_data(events, &event_count) == 0 && event_count == 4);
  EXPECT(events[0].ofs == 0x43 && events[0].data == 0x80);
  EXPECT(events[1].ofs == 0x43 && events[1].data == 0);
  EXPECT(events[2].ofs == 0x57 && events[2].data == 0x80);
  EXPECT(events[3].ofs == 0x57 && events[3].data == 0);
  for (int command = 0; command < 171; ++command) {
    EXPECT(input.command_state(command) == 0 && !input.extended_command_pressed(command));
    EXPECT(!input.command_has_extended_binding(command));
  }
  EXPECT(!input.key_suppressed(0x43) && !input.key_suppressed(0x57));
}

TEST(extended_sdl_buttons_snapshot_and_legacy_latches) {
  SdlInput input;
  size_t count = 0;
  EXPECT(input.set_input_bindings(fixture("extended-buttons.txt",
      "CC_MW3_INPUT_V1\nMOUSE 61 4\nMOUSE 62 5\nCOMBO 63 1 2 K:11 M:5\n"), &count));
  EXPECT(count == 3 && input.command_has_extended_binding(62) && !input.command_has_extended_binding(0));
  acquire(input, Input::kMouse);
  acquire(input, Input::kKeyboard);
  button(input, SDL_BUTTON_LEFT, true);
  button(input, SDL_BUTTON_LEFT, false);
  button(input, SDL_BUTTON_X1, true);
  button(input, SDL_BUTTON_X1, false);
  button(input, SDL_BUTTON_X2, true);
  button(input, SDL_BUTTON_X2, false);
  const auto mouse = poll(input);
  EXPECT(mouse.buttons[0] == 0x80 && mouse.buttons[3] == 0x80 && input.mouse_buttons == 0);
  EXPECT(input.mouse_input_down(1) && input.mouse_input_down(4) && input.mouse_input_down(5));
  EXPECT(input.command_state(61) == zin::kPressed && input.extended_command_pressed(61));
  EXPECT(!input.joystick() && input.command_state(62) == zin::kPressed && input.extended_command_pressed(62));
  const auto next = poll(input);
  EXPECT(next.buttons[0] == 0 && next.buttons[3] == 0);
  EXPECT(!input.mouse_input_down(5) && input.command_state(62) == zin::kReleased);

  // A begin_poll without a legacy device read still consumes X2's latch.
  button(input, SDL_BUTTON_X2, true);
  button(input, SDL_BUTTON_X2, false);
  input.begin_poll(false, true);
  EXPECT(input.mouse_input_down(5));
  input.begin_poll(false, true);
  EXPECT(!input.mouse_input_down(5));
  button(input, SDL_BUTTON_X2, true);
  button(input, SDL_BUTTON_X2, false);
  platform::MouseState direct{};
  EXPECT(input.mouse_state(&direct) == 0);
  EXPECT(poll(input).buttons[3] == 0 && !input.mouse_input_down(5));

  key(input, SDL_SCANCODE_W, true);
  button(input, SDL_BUTTON_X2, true);
  poll(input);
  EXPECT(input.mouse_input_down(5) && input.mouse_suppressed(5) && input.key_suppressed(0x11));
  EXPECT(input.extended_command_pressed(63) && input.command_state(62) == 0);
  key(input, SDL_SCANCODE_W, false);
  poll(input);
  EXPECT(input.mouse_input_down(5) && !input.mouse_suppressed(5) && !input.key_suppressed(0x11));
  EXPECT(input.command_state(62) == zin::kPressed && !input.extended_command_pressed(62));
  input.unacquire(Input::kMouse);
  input.begin_poll(false, true);
  EXPECT(!input.mouse_input_down(5) && input.command_state(62) == 0);
}

TEST(extended_sdl_wheel_routes_at_poll_boundary) {
  SdlInput input;
  input.set_input_bindings(fixture("extended-wheel.txt", "CC_MW3_INPUT_V1\nMOUSE 61 6\n"));
  bool mission = false;
  input.in_mission = [&] { return mission; };
  acquire(input, Input::kMouse);
  poll(input, false, false);
  mission = true;
  wheel(input, 0.5f);
  wheel(input, -0.5f);
  EXPECT(poll(input).z == -60 && !input.mouse_input_down(6));
  wheel(input, 0.5f);
  EXPECT(poll(input).z == 0 && input.extended_command_pressed(61));
  wheel(input, 1.25f);  // first event for the new text-entry poll
  EXPECT(poll(input, true).z == 150 && !input.mouse_input_down(6) && input.command_state(61) == 0);
  wheel(input, 0.75f);  // first event back in commands
  EXPECT(poll(input).z == 0 && !input.mouse_input_down(6));
  wheel(input, 0.25f);
  EXPECT(poll(input).z == 0 && input.mouse_input_down(6));
  mission = false;
  wheel(input, 0.5f);
  EXPECT(poll(input, false, false).z == 60 && !input.extended_command_pressed(61));
  wheel(input, 12.0f);
  wheel(input, -1.0f);
  for (int i = 0; i < 9; ++i) {
    const bool pulse = i < 8 && i % 2 == 0;
    EXPECT(poll(input).z == (i == 0 ? -120 : 0));
    EXPECT(input.mouse_input_down(6) == pulse && input.extended_command_pressed(61) == pulse);
  }

  // A headlight-only binding routes the other direction independently.
  input.set_headlight_wheel(2);
  wheel(input, 0.5f);
  wheel(input, -0.75f);
  EXPECT(poll(input).z == 0 && !input.mouse_input_down(6) && !input.mouse_input_down(7));
  wheel(input, -0.25f);
  EXPECT(poll(input).z == 0 && !input.mouse_input_down(6) && input.mouse_input_down(7));
  wheel(input, 0.5f);
  EXPECT(poll(input).z == 0 && input.mouse_input_down(6) && !input.mouse_input_down(7));

  input.set_headlight_wheel(0);
  input.set_input_bindings(fixture("extended-wheel-chord.txt", "CC_MW3_INPUT_V1\nCOMBO 62 1 2 K:11 M:7\n"));
  acquire(input, Input::kKeyboard);
  key(input, SDL_SCANCODE_W, true);
  wheel(input, -1.0f);
  EXPECT(poll(input).z == 0 && input.mouse_suppressed(7) && input.extended_command_pressed(62));
}

// #693: the lancemate select keys need keyboard focus only (not the mouse), a
// tap between two polls counts once, and focus loss drops a latched press.
TEST(extended_sdl_lancemate_keys_need_only_keyboard_focus) {
  SdlInput input;
  input.set_input_bindings(fixture("lancemate-keys.txt", "CC_MW3_INPUT_V1\nKEY 167 0 K:3B\n"));
  bool mission = true;
  input.in_mission = [&] { return mission; };
  input.windowed = [] { return true; };
  acquire(input, Input::kMouse);
  acquire(input, Input::kKeyboard);
  poll(input);
  auto tap = [&](SDL_Scancode scan) {
    key(input, scan, true);
    key(input, scan, false);
  };

  tap(SDL_SCANCODE_F1);  // pressed and let go between two polls
  poll(input);
  EXPECT(input.extended_command_pressed(167) && !input.extended_command_pressed(168));
  poll(input);
  EXPECT(!input.extended_command_pressed(167));
  tap(SDL_SCANCODE_2);  // lancemate 2's default key; lancemate 1's 1 was replaced by F1
  tap(SDL_SCANCODE_1);
  poll(input);
  EXPECT(input.extended_command_pressed(168) && !input.extended_command_pressed(167));

  // The mouse let go in a window (Ctrl+Alt): the keys still pick.
  key(input, SDL_SCANCODE_LCTRL, true);
  key(input, SDL_SCANCODE_LALT, true);
  key(input, SDL_SCANCODE_LALT, false);
  key(input, SDL_SCANCODE_LCTRL, false);
  EXPECT(input.released());
  poll(input);
  tap(SDL_SCANCODE_F1);
  poll(input);
  EXPECT(input.extended_command_pressed(167));

  // A press latched before the focus went is dropped; without focus nothing counts.
  tap(SDL_SCANCODE_F1);
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  input.on_event(focus);
  poll(input);
  EXPECT(!input.extended_command_pressed(167));
  tap(SDL_SCANCODE_F1);
  poll(input);
  EXPECT(!input.extended_command_pressed(167));
  // Text entry and commands off read nothing either.
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  input.on_event(focus);
  tap(SDL_SCANCODE_F1);
  poll(input, true);
  EXPECT(!input.extended_command_pressed(167));
  tap(SDL_SCANCODE_F1);
  poll(input, false, false);
  EXPECT(!input.extended_command_pressed(167));
}

// #693: each modifier reaches the lancemate keys as its own bit through
// on_event (Alt 1, Ctrl 2, Shift 4), and an OS key repeat is no new press.
TEST(extended_sdl_lancemate_keys_match_modifiers_and_skip_repeats) {
  SdlInput input;
  input.set_input_bindings(fixture("lancemate-mods.txt",
                                   "CC_MW3_INPUT_V1\nKEY 167 1 K:3B\nKEY 168 2 K:3B\nKEY 169 4 K:3B\n"
                                   "KEY 170 NONE\n"));
  input.in_mission = [] { return true; };
  input.windowed = [] { return true; };
  acquire(input, Input::kMouse);
  acquire(input, Input::kKeyboard);
  poll(input);
  const std::pair<SDL_Keymod, unsigned> cases[] = {
      {SDL_KMOD_LALT, 167}, {SDL_KMOD_LCTRL, 168}, {SDL_KMOD_LSHIFT, 169}};
  for (const auto& [mod, cmd] : cases) {
    key(input, SDL_SCANCODE_F1, true, mod);
    key(input, SDL_SCANCODE_F1, false, mod);
    poll(input);
    for (unsigned other = 167; other <= 170; ++other)
      EXPECT(input.extended_command_pressed(other) == (other == cmd));
  }
  // Plain F1 picks no one, and lancemate 4 has no keys: its default 4 is cleared.
  key(input, SDL_SCANCODE_F1, true);
  key(input, SDL_SCANCODE_F1, false);
  key(input, SDL_SCANCODE_4, true);
  key(input, SDL_SCANCODE_4, false);
  poll(input);
  for (unsigned cmd = 167; cmd <= 170; ++cmd) EXPECT(!input.extended_command_pressed(cmd));
  // Held with Alt: the first press picks, the OS's repeats don't.
  key(input, SDL_SCANCODE_F1, true, SDL_KMOD_LALT);
  poll(input);
  EXPECT(input.extended_command_pressed(167));
  key(input, SDL_SCANCODE_F1, true, SDL_KMOD_LALT, true);
  poll(input);
  EXPECT(!input.extended_command_pressed(167));
}

TEST(extended_sdl_focus_loading_mission_and_mute_clear_input) {
  SdlInput input;
  input.set_input_bindings(fixture("extended-reset.txt",
      "CC_MW3_INPUT_V1\nMOUSE 61 6\nCOMBO 62 1 2 K:11 M:5\n"));
  bool mission = false;
  input.in_mission = [&] { return mission; };
  input.windowed = [] { return true; };
  acquire(input, Input::kMouse);
  acquire(input, Input::kKeyboard);
  auto prime = [&] {
    key(input, SDL_SCANCODE_W, true);
    button(input, SDL_BUTTON_X2, true);
    wheel(input, 2.5f);
    EXPECT(poll(input).z == 0);
    EXPECT(input.mouse_suppressed(5) && input.key_suppressed(0x11) && input.mouse_input_down(6));
    wheel(input, 1.0f);  // pending event plus queued and fractional state
  };
  auto cleared = [&] {
    for (int i = 0; i < 3; ++i) {
      EXPECT(poll(input).z == 0);
      EXPECT(!input.mouse_input_down(5) && !input.mouse_input_down(6));
      EXPECT(!input.mouse_suppressed(5) && !input.key_suppressed(0x11));
      EXPECT(input.command_state(61) == 0 && input.command_state(62) == 0);
    }
    wheel(input, 0.5f);
    EXPECT(poll(input).z == 0 && !input.mouse_input_down(6));
    input.discard_loading_input();
  };

  prime();
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  input.on_event(focus);
  EXPECT(!input.mouse_input_down(6) && !input.key_suppressed(0x11));
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  input.on_event(focus);
  cleared();

  prime();
  input.discard_loading_input();
  cleared();

  prime();
  mission = true;
  EXPECT(poll(input).z == 0 && !input.mouse_input_down(5));
  button(input, SDL_BUTTON_X2, true);  // stale down while the transition press is still held
  EXPECT(poll(input).z == 0 && !input.mouse_input_down(5));
  button(input, SDL_BUTTON_X2, false);
  cleared();

  prime();
  mission = false;
  cleared();
  mission = true;
  poll(input);  // enter before priming the release chord
  prime();
  key(input, SDL_SCANCODE_LCTRL, true);
  key(input, SDL_SCANCODE_LALT, true);
  key(input, SDL_SCANCODE_LALT, false);
  key(input, SDL_SCANCODE_LCTRL, false);
  EXPECT(input.released());
  EXPECT(poll(input).z == 0 && !input.mouse_input_down(5) && !input.mouse_input_down(6));
  button(input, SDL_BUTTON_X2, false);
  button(input, SDL_BUTTON_X2, true);  // recapture click is swallowed
  EXPECT(!input.released());
  cleared();
}

TEST(extended_sdl_merges_virtual_controller_and_mouse_actions) {
  EXPECT(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.name = "mw3 extended input test pad";
  const auto id = SDL_AttachVirtualJoystick(&desc);
  SDL_Gamepad* pad = SDL_OpenGamepad(id);
  EXPECT(pad != nullptr);
  if (!pad) {
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  SdlInput input;
  input.joystick_disabled = true;  // require the virtual profile's identity to match
  input.controller_profile_path = virtual_pad_profile(id, pad, "extended-controller.txt", 61);
  input.set_input_bindings(fixture("extended-controller-mouse.txt", "CC_MW3_INPUT_V1\nMOUSE 61 5\n"));
  acquire(input, Input::kJoystick);
  acquire(input, Input::kMouse);
  platform::JoyState joy{};
  EXPECT(input.joystick_state(&joy) == 0);  // neutral sample arms the profile
  EXPECT(SDL_SetJoystickVirtualButton(SDL_GetGamepadJoystick(pad), SDL_GAMEPAD_BUTTON_SOUTH, true));
  EXPECT(input.joystick_state(&joy) == 0 && input.command_state(61) == zin::kPressed);
  button(input, SDL_BUTTON_X2, true);
  poll(input);
  EXPECT(input.joystick_state(&joy) == 0 && input.command_state(61) == (zin::kHeld | zin::kPressed));
  EXPECT(poll(input, true).z == 0 && input.command_state(61) == zin::kHeld);
  input.close(Input::kJoystick);
  poll(input);
  EXPECT(input.command_state(61) == zin::kPressed);
  SDL_CloseGamepad(pad);
  SDL_DetachVirtualJoystick(id);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// #693: a lancemate's joystick button, through the host in the game's order
// (begin_poll reads the previous joystick read, then the game reads afresh),
// on a gamepad: after loading, text entry or a focus loss, a button held
// across picks nothing until let go and pressed again, and then it picks.
TEST(extended_sdl_lancemate_joystick_button_needs_a_release_after_a_reset) {
  EXPECT(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.name = "mw3 lancemate joystick test pad";
  const auto id = SDL_AttachVirtualJoystick(&desc);
  SDL_Gamepad* pad = SDL_OpenGamepad(id);
  EXPECT(pad != nullptr);
  if (!pad) {
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  SdlInput input;
  input.joystick_disabled = true;  // the virtual pad, not a real device plugged in
  input.controller_profile_path = virtual_pad_profile(id, pad, "lancemate-pad.txt", 0);
  // The pad's South button is DirectInput button 1.
  input.set_input_bindings(fixture("lancemate-joy.txt", "CC_MW3_INPUT_V1\nJOY 169 1\n"));
  input.in_mission = [] { return true; };
  input.windowed = [] { return true; };
  acquire(input, Input::kJoystick);
  acquire(input, Input::kMouse);
  acquire(input, Input::kKeyboard);
  platform::JoyState joy{};
  auto south = [&](bool down) {
    EXPECT(SDL_SetJoystickVirtualButton(SDL_GetGamepadJoystick(pad), SDL_GAMEPAD_BUTTON_SOUTH, down));
  };
  auto step = [&](bool text = false) {
    poll(input, text);
    const bool picked = input.extended_command_pressed(169);
    input.joystick_state(&joy);
    return picked;
  };
  // A press and a release, then a new press, pick once each.
  auto press_again_picks = [&] {
    south(false);
    EXPECT(!step());  // the read sees it up
    south(true);
    EXPECT(!step());  // the stale read still has it up
    EXPECT(step());
    EXPECT(!step());  // held: no new pick
  };
  step();
  press_again_picks();

  // Loading with the button held: nothing until a new press.
  input.discard_loading_input();
  EXPECT(!step() && !step());
  press_again_picks();

  // Text entry (the chat) with the button held, closed with it still held.
  EXPECT(!step(true) && !step(true));
  EXPECT(!step() && !step());
  press_again_picks();

  // Let go while unfocused and pressed again before the focus is back.
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  input.on_event(focus);
  south(false);
  input.joystick_state(&joy);
  south(true);
  input.joystick_state(&joy);
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  input.on_event(focus);
  EXPECT(!step() && !step());
  press_again_picks();

  SDL_CloseGamepad(pad);
  SDL_DetachVirtualJoystick(id);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

TEST(extended_sdl_input_cli_rejects_invalid_arguments_and_files) {
  const auto root = fs::path(MW3_TEST_TMP) / "input CLI";
  fs::create_directories(root / "zbd");
  std::ofstream(root / "zbd" / "reader.zbd").put('\0');  // startup only checks for presence
  const auto install = root.generic_string();
  const auto invalid = fixture("extended-invalid.txt", "CC_MW3_INPUT_V1\nMOUSE 61 8\n");
  const auto missing = (root / "missing.txt").generic_string();
  auto run = [&](std::initializer_list<const char*> operands, int expected, std::string_view message) {
    const auto write = install + "/write-" + std::to_string(operands.size()) + "-" +
                       std::to_string(expected);
    fs::create_directories(write);
    std::vector<const char*> argv{MW3_BIN, "--hidden", "--nosound", "--no-launcher", "--frames", "1", "--install",
                                  install.c_str(), "--write-dir", write.c_str(), "--cc-input"};
    argv.insert(argv.end(), operands);
    argv.push_back(nullptr);
    const auto props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv.data());
    SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
    SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
    SDL_Process* child = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    EXPECT(child != nullptr);
    if (!child) return;
    int status = -1;
    size_t size = 0;
    char* bytes = static_cast<char*>(SDL_ReadProcess(child, &size, &status));
    std::string output = bytes ? std::string(bytes, size) : std::string{};
    SDL_free(bytes);
    SDL_DestroyProcess(child);
    // With no console on Windows the program writes its startup errors to mw3.log.
    std::ifstream log(fs::path(write) / "mw3.log");
    output.append(std::istreambuf_iterator<char>(log), std::istreambuf_iterator<char>());
    std::printf("  --cc-input child exit %d (expected %d): %.*s\n",
                status, expected, static_cast<int>(message.size()), message.data());
    if (status != expected || output.find(message) == output.npos) std::printf("%s\n", output.c_str());
    EXPECT(status == expected && output.find(message) != output.npos);
  };
  run({}, 2, "--cc-input requires a file path");
  run({""}, 2, "--cc-input requires a file path");
  run({"--other-flag"}, 2, "--cc-input requires a file path");
  run({missing.c_str()}, 1, "Cannot open MW3 input bindings:");
  run({invalid.c_str()}, 1, "Invalid MW3 input number: 8");
}

// Ours (#781): photo gates must not change the existing combo/text modifier rules.
TEST(photo_input_modifier_polling_preserves_unopened_behavior_and_release_gates) {
  const SDL_Keymod previous_modifiers = SDL_GetModState();
  // The test runner hides the keyboard's modifiers from every test; this one sets its own.
  const bool hands_off = platform::pointer_hands_off();
  platform::set_pointer_hands_off(false);
  SdlInput input;
  input.photo_input_enabled = true;
  acquire(input, Input::kKeyboard);
  acquire(input, Input::kMouse);
  input.set_input_bindings(fixture("photo-modifier.txt",
      "CC_MW3_INPUT_V1\nCOMBO 63 1 2 K:2a M:5\n"));
  SDL_SetModState(SDL_KMOD_LSHIFT);
  key(input, SDL_SCANCODE_LSHIFT, true, SDL_KMOD_LSHIFT);
  button(input, SDL_BUTTON_X2, true);
  poll(input);
  EXPECT(input.key_suppressed(0x2a));
  sdlfe::SdlZinHost host(&input);
  uint8_t keyboard[256] = {};
  EXPECT(host.keyboard_state(keyboard));
  EXPECT(keyboard[0x10] == 0x80); // A combo never changed text's modifier polling before photo.
  input.set_photo_quarantine(true);
  EXPECT(host.keyboard_state(keyboard) && keyboard[0x10] == 0);
  input.set_photo_quarantine(false);
  EXPECT(host.keyboard_state(keyboard) && keyboard[0x10] == 0);
  SDL_Event release{};
  release.type = SDL_EVENT_KEY_UP;
  release.key.scancode = SDL_SCANCODE_LSHIFT;
  input.observe_photo_input(release);
  input.on_event(release);
  key(input, SDL_SCANCODE_LSHIFT, true, SDL_KMOD_LSHIFT);
  EXPECT(host.keyboard_state(keyboard) && keyboard[0x10] == 0x80);
  SDL_SetModState(previous_modifiers);
  platform::set_pointer_hands_off(hands_off);
}

// Ours (#781): a physical pad held through photo exit cannot reopen its own gate.
TEST(photo_input_controller_requires_real_neutral_after_quarantine) {
  EXPECT(SDL_InitSubSystem(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc descriptor;
  SDL_INIT_INTERFACE(&descriptor);
  descriptor.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  descriptor.naxes = SDL_GAMEPAD_AXIS_COUNT;
  descriptor.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  descriptor.name = "mw3 photo quarantine pad";
  const auto identifier = SDL_AttachVirtualJoystick(&descriptor);
  SDL_Gamepad* pad = SDL_OpenGamepad(identifier);
  EXPECT(pad != nullptr);
  if (!pad) {
    if (identifier) SDL_DetachVirtualJoystick(identifier);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    return;
  }
  {
    SdlInput input;
    input.joystick_disabled = true;
    input.controller_profile_path = virtual_pad_profile(identifier, pad, "photo-pad.txt", 61);
    acquire(input, Input::kJoystick);
    platform::JoyState joystick;
    input.joystick_state(&joystick);
    auto* raw = SDL_GetGamepadJoystick(pad);
    EXPECT(SDL_SetJoystickVirtualAxis(raw, SDL_GAMEPAD_AXIS_LEFTX, 24000));
    EXPECT(SDL_SetJoystickVirtualButton(raw, SDL_GAMEPAD_BUTTON_SOUTH, true));
    input.set_photo_quarantine(true);
    for (int sample = 0; sample < 3; ++sample) {
      EXPECT(input.joystick_state(&joystick) == 0);
      EXPECT(joystick.buttons[0] == 0 && joystick.x == 32768);
      EXPECT(input.command_state(61) == 0);
    }
    input.set_photo_quarantine(false);
    for (int sample = 0; sample < 3; ++sample) {
      input.joystick_state(&joystick);
      EXPECT(joystick.buttons[0] == 0 && joystick.x == 32768);
      EXPECT(input.command_state(61) == 0);
    }
    EXPECT(SDL_SetJoystickVirtualButton(raw, SDL_GAMEPAD_BUTTON_SOUTH, false));
    // Button release alone must not admit a physically held axis.
    input.joystick_state(&joystick);
    EXPECT(joystick.x == 32768);
    EXPECT(SDL_SetJoystickVirtualAxis(raw, SDL_GAMEPAD_AXIS_LEFTX, 0));
    input.joystick_state(&joystick);
    input.joystick_state(&joystick); // neutral sample rearms the controller profile
    EXPECT(SDL_SetJoystickVirtualButton(raw, SDL_GAMEPAD_BUTTON_SOUTH, true));
    input.joystick_state(&joystick);
    EXPECT(joystick.buttons[0] == 0x80 && input.command_state(61) == zin::kPressed);
  }
  SDL_CloseGamepad(pad);
  SDL_DetachVirtualJoystick(identifier);
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

// Ours (#781): a stick's throttle rests wherever the player left it, never at
// the centre. Photo mode must give it back unchanged and must not wait for it
// to be centred before the stick's buttons work again.
TEST(photo_input_stick_throttle_keeps_its_reading_and_never_holds_the_release_gate) {
  EXPECT(SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc descriptor;
  SDL_INIT_INTERFACE(&descriptor);
  descriptor.type = SDL_JOYSTICK_TYPE_FLIGHT_STICK;
  descriptor.naxes = 6;
  descriptor.nbuttons = 12;
  descriptor.nhats = 1;
  descriptor.name = "mw3 photo quarantine stick";
  const auto identifier = SDL_AttachVirtualJoystick(&descriptor);
  SDL_Joystick* stick = SDL_OpenJoystick(identifier);  // the test's handle, to move it
  EXPECT(stick != nullptr);
  if (!stick) {
    if (identifier) SDL_DetachVirtualJoystick(identifier);
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD);
    return;
  }
  {
    SdlInput input;
    input.joystick_want = descriptor.name;  // the virtual stick, not a real device plugged in
    acquire(input, Input::kJoystick);
    for (uint32_t axis = 0; axis < 6; ++axis) input.joystick_set_range(4 * axis, -1000, 1000);
    EXPECT(SDL_SetJoystickVirtualAxis(stick, 2, 16384));  // Z, the throttle, at three quarters
    EXPECT(SDL_SetJoystickVirtualButton(stick, 0, true));
    platform::JoyState joystick;
    EXPECT(input.joystick_state(&joystick) == 0);
    const int32_t throttle = joystick.z;
    EXPECT(throttle > 400 && joystick.buttons[0] == 0x80);
    input.set_photo_quarantine(true);
    input.joystick_state(&joystick);
    EXPECT(joystick.z == throttle && joystick.buttons[0] == 0);
    input.set_photo_quarantine(false);
    for (int sample = 0; sample < 3; ++sample) {
      input.joystick_state(&joystick);
      EXPECT(joystick.z == throttle);    // no jump to half throttle on return to play
      EXPECT(joystick.buttons[0] == 0);  // held through the exit: not a press
    }
    EXPECT(SDL_SetJoystickVirtualButton(stick, 0, false));
    input.joystick_state(&joystick);  // released, the throttle still off centre: the gate opens
    EXPECT(SDL_SetJoystickVirtualButton(stick, 0, true));
    input.joystick_state(&joystick);
    EXPECT(joystick.buttons[0] == 0x80 && joystick.z == throttle);
  }
  SDL_CloseJoystick(stick);
  SDL_DetachVirtualJoystick(identifier);
  SDL_QuitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD);
}
