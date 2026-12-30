// Ours (#781): authored event routing, camera input and capture-frame text checks.
#include "check.h"
#include "frontend/sdl/photo_mode_view.h"
#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sdl_render3d.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app_engine.h"
#include "mech3/app_states.h"
#include "frontend/sdl/watch_launch.h"

#include <filesystem>
#include <fstream>
#include <cmath>
#include <algorithm>

namespace {
struct PhotoRenderer : sdlfe::FrameRenderer {
  int draws = 0, flushes = 0, textures = 0;
  bool time_held = false;
  bool ok() const override { return true; }
  int32_t create_texture(int, int, const uint8_t*, uint8_t) override { return ++textures; }
  void release_texture(int32_t) override {}
  void update_texture(int32_t, int, int, const uint8_t*) override {}
  void set_viewport(int, int, int, int) override {}
  void clear(bool, uint8_t, uint8_t, uint8_t) override {}
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive, const platform::TLVertex*, int, const platform::DrawState&) override { ++draws; }
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void present() override {}
  void capture_next(const char*) override {}
  void flush() override { ++flushes; }
  bool viewport(int* x, int* y, int* width, int* height) const override {
    *x = *y = 0; *width = 1280; *height = 720;
    return true;
  }
  void set_shape(const sdlfe::FrameShape*) override {}
  void set_photo_time_hold(bool held) override { time_held = held; }
  void fail_capture() { fail_png_capture("authored readback failure"); }
};
struct PhotoViewFixture {
  mech3::GameEngine engine{mech3::Platform{}, ""};
  sdlfe::SdlInput input;
  PhotoRenderer renderer;
  sdlfe::SdlPump pump{&input, nullptr};
  sdlfe::PhotoModeView view{engine, input, renderer, MW3_TEST_TMP};
  uint64_t nanoseconds = 1000000000;
  bool eligible = true;
  PhotoViewFixture() {
    mech3::states().core.photo_mode.teardown();
    input.open(platform::Input::kKeyboard);
    input.acquire(platform::Input::kKeyboard);
    input.open(platform::Input::kMouse);
    input.acquire(platform::Input::kMouse);
    view.eligible = [&] { return eligible; };
    view.now_ns = [&] { return nanoseconds; };
    pump.intercept = [&](const SDL_Event& event) { return view.handle(event); };
  }
  ~PhotoViewFixture() { mech3::states().core.photo_mode.teardown(); }
  void key(SDL_Scancode code, bool down, bool repeat = false, SDL_Keymod modifiers = SDL_KMOD_NONE) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = code; event.key.repeat = repeat; event.key.mod = modifiers;
    pump.handle(event);
  }
  void tap(SDL_Scancode code) { key(code, true); key(code, false); }
  void button(bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = SDL_BUTTON_LEFT;
    pump.handle(event);
  }
  void expect_no_keys() {
    platform::KeyEvent events[16]; uint32_t count = 16;
    EXPECT(input.keyboard_data(events, &count) == 0); EXPECT(count == 0);
  }
};
}

TEST(photo_view_quarantines_held_keys_mouse_and_exit_releases) {
  PhotoViewFixture fixture;
  fixture.key(SDL_SCANCODE_W, true);
  fixture.button(true);
  fixture.tap(SDL_SCANCODE_F11);
  EXPECT(mech3::states().core.photo_mode.frozen());
  EXPECT(fixture.input.photo_quarantined());
  fixture.expect_no_keys();
  fixture.key(SDL_SCANCODE_A, true);
  fixture.key(SDL_SCANCODE_A, false);
  fixture.key(SDL_SCANCODE_F11, true, true); // OS repeat cannot exit
  EXPECT(mech3::states().core.photo_mode.frozen());
  fixture.tap(SDL_SCANCODE_ESCAPE);
  EXPECT(!mech3::states().core.photo_mode.frozen());
  EXPECT(!fixture.renderer.time_held);
  fixture.key(SDL_SCANCODE_W, true, true);
  fixture.expect_no_keys();
  fixture.key(SDL_SCANCODE_W, false); // release itself must not become a game edge
  fixture.button(false);
  fixture.expect_no_keys();
  platform::MouseState mouse;
  EXPECT(fixture.input.mouse_state(&mouse) == 0);
  EXPECT(mouse.buttons[0] == 0);
  fixture.key(SDL_SCANCODE_W, true);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 1 && events[0].ofs == 0x11 && events[0].data == 0x80);
  fixture.button(true);
  EXPECT(fixture.input.mouse_state(&mouse) == 0);
  EXPECT(mouse.buttons[0] == 0x80);
}

TEST(photo_view_preserves_pump_precedence_focus_and_quit) {
  PhotoViewFixture fixture;
  int fullscreen = 0, overlay_events = 0;
  fixture.pump.toggle_fullscreen = [&] { ++fullscreen; };
  fixture.pump.overlay_event = [&](const SDL_Event& event) {
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_F11) {
      ++overlay_events; return true;
    }
    return false;
  };
  fixture.tap(SDL_SCANCODE_F11);
  EXPECT(overlay_events == 1);
  EXPECT(!mech3::states().core.photo_mode.frozen());
  fixture.pump.overlay_event = {};
  fixture.tap(SDL_SCANCODE_F11);
  fixture.key(SDL_SCANCODE_RETURN, true, false, SDL_KMOD_ALT);
  fixture.key(SDL_SCANCODE_RETURN, false);
  EXPECT(fullscreen == 1 && mech3::states().core.photo_mode.frozen());
  fixture.view.update();
  fixture.key(SDL_SCANCODE_W, true);
  fixture.nanoseconds += 100000000;
  fixture.view.update();
  const auto moved = fixture.view.camera().pose();
  EXPECT(moved.eye[2] > 0);
  SDL_Event event{}; event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  fixture.pump.handle(event);
  fixture.nanoseconds += 60000000000ull;
  fixture.view.update();
  event.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  fixture.pump.handle(event);
  fixture.view.update();
  EXPECT(fixture.view.camera().pose().eye[2] == moved.eye[2]);
  EXPECT(mech3::states().core.photo_mode.frozen());
  event.type = SDL_EVENT_QUIT;
  EXPECT(!fixture.view.handle(event));
  event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
  EXPECT(!fixture.view.handle(event));
}

TEST(photo_view_controls_and_capture_frame_excludes_all_frontend_text) {
  PhotoViewFixture fixture;
  fixture.tap(SDL_SCANCODE_F11);
  fixture.view.update();
  fixture.key(SDL_SCANCODE_D, true);
  fixture.key(SDL_SCANCODE_E, true);
  fixture.key(SDL_SCANCODE_X, true);
  fixture.key(SDL_SCANCODE_RIGHT, true);
  fixture.key(SDL_SCANCODE_PAGEDOWN, true);
  fixture.nanoseconds += 100000000;
  fixture.view.update();
  const auto pose = fixture.view.camera().pose();
  EXPECT(pose.eye[0] < 0);
  EXPECT(pose.eye[1] > 0);
  EXPECT(pose.roll > 0);
  // The existing photo math uses negative yaw to look screen-right.
  EXPECT(pose.yaw < 0);
  EXPECT(pose.vertical_fov_degrees > 60);
  fixture.tap(SDL_SCANCODE_R);
  EXPECT(fixture.view.camera().pose().roll == 0);
  EXPECT(fixture.view.camera().pose().vertical_fov_degrees == 60);
  fixture.tap(SDL_SCANCODE_EQUALS);
  fixture.view.update();
  EXPECT(fixture.view.camera().movement_speed() > mech3::photo::kDefaultSpeed);
  fixture.tap(SDL_SCANCODE_H);
  EXPECT(!mech3::states().core.photo_mode.hud_shown());
  fixture.tap(SDL_SCANCODE_F1);
  EXPECT(!fixture.view.legend_shown());
  fixture.tap(SDL_SCANCODE_F1);
  EXPECT(fixture.view.overlay_visible());
  fixture.view.pre_present();
  EXPECT(fixture.renderer.draws > 0 && fixture.renderer.flushes == 1);
  const int draws = fixture.renderer.draws;
  fixture.tap(SDL_SCANCODE_F9);
  fixture.tap(SDL_SCANCODE_F9); // only one request remains pending
  EXPECT(fixture.renderer.png_capture_pending());
  EXPECT(!fixture.view.overlay_visible());
  fixture.view.pre_present();
  EXPECT(fixture.renderer.draws == draws);
  fixture.renderer.fail_capture();
  fixture.view.pre_present();
  EXPECT(mech3::states().core.photo_mode.frozen());
  EXPECT(fixture.renderer.draws > draws);
}

TEST(photo_view_rebound_hotkeys_and_ineligible_mission_pass_through) {
  PhotoViewFixture fixture;
  const auto path = std::filesystem::path(MW3_TEST_TMP) / "photo-view-bindings.txt";
  { std::ofstream file(path); file << "CC_MW3_INPUT_V1\nHOTKEY PHOTO 0 K:58\nHOTKEY SCREENSHOT 0 K:42\n"; }
  fixture.input.set_input_bindings(path.generic_string());
  fixture.tap(SDL_SCANCODE_F11);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 2 && events[0].ofs == 0x57);
  fixture.eligible = false;
  fixture.tap(SDL_SCANCODE_F12);
  count = 8; fixture.input.keyboard_data(events, &count);
  EXPECT(count == 2 && !mech3::states().core.photo_mode.frozen());
  fixture.eligible = true;
  fixture.tap(SDL_SCANCODE_F8);
  EXPECT(fixture.renderer.png_capture_pending()); // normal mission screenshot
  fixture.renderer.fail_capture();
  fixture.view.update();
  fixture.tap(SDL_SCANCODE_F12);
  EXPECT(mech3::states().core.photo_mode.frozen());
}

// Ours (#781): the renderer viewport is logical; projection must match the fitted pixel frame.
TEST(photo_view_untouched_entry_and_fitted_window_aspect) {
  PhotoViewFixture fixture;
  EXPECT(SDL_InitSubSystem(SDL_INIT_VIDEO));
  SDL_Window* window = SDL_CreateWindow("Photo aspect fixture", 1920, 1080, SDL_WINDOW_HIDDEN);
  EXPECT(window != nullptr);
  if (!window) return;
  fixture.input.window = window;
  sdlfe::FrameShape shape{1024, 768, true};
  fixture.input.shape = &shape;
  fixture.tap(SDL_SCANCODE_F11);
  auto& photo = mech3::states().core.photo_mode;
  fixture.view.update();
  fixture.nanoseconds += 100000000;
  fixture.view.update();
  EXPECT(!photo.has_custom_pose());
  fixture.tap(SDL_SCANCODE_H);
  fixture.tap(SDL_SCANCODE_F1);
  fixture.tap(SDL_SCANCODE_EQUALS);
  fixture.view.update();
  EXPECT(!photo.has_custom_pose());
  SDL_Event motion{};
  motion.type = SDL_EVENT_MOUSE_MOTION;
  motion.motion.xrel = 5;
  fixture.pump.handle(motion);
  fixture.view.update();
  EXPECT(photo.has_custom_pose());
  EXPECT(std::abs(photo.draw_aspect() - 4.0f / 3.0f) < 0.00001f);
  // A resize must use the same rounded fit_rect as both scene renderers.
  SDL_SetWindowSize(window, 1000, 700);
  SDL_SyncWindow(window);
  shape.frame_w = 1920; shape.frame_h = 1080;
  fixture.tap(SDL_SCANCODE_R);
  fixture.view.update();
  int width = 0, height = 0;
  SDL_GetWindowSizeInPixels(window, &width, &height);
  const auto fitted = sdlfe::fit_rect(float(width), float(height), fixture.input.effective_shape());
  EXPECT(std::abs(photo.draw_aspect() - fitted.w / fitted.h) < 0.00001f);
  fixture.input.window = nullptr;
  fixture.input.shape = nullptr;
  SDL_DestroyWindow(window);
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

// Ours (#781): releases while away produce no SDL events, so old gates must not eat new presses.
TEST(photo_view_focus_loss_forgets_released_keys_buttons_and_hotkeys) {
  PhotoViewFixture fixture;
  fixture.key(SDL_SCANCODE_W, true);
  fixture.button(true);
  fixture.key(SDL_SCANCODE_F11, true);
  EXPECT(mech3::states().core.photo_mode.frozen());
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  fixture.pump.handle(focus);
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  fixture.pump.handle(focus);
  fixture.tap(SDL_SCANCODE_ESCAPE);
  fixture.eligible = false; // F11 is an ordinary game binding outside an eligible mission.
  fixture.expect_no_keys();
  fixture.key(SDL_SCANCODE_W, true);
  fixture.key(SDL_SCANCODE_F11, true);
  fixture.button(true);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 2 && events[0].ofs == 0x11 && events[0].data == 0x80 &&
         events[1].ofs == 0x57 && events[1].data == 0x80);
  fixture.expect_no_keys();
  platform::MouseState mouse{};
  EXPECT(fixture.input.mouse_state(&mouse) == 0 && mouse.buttons[0] == 0x80);
  fixture.key(SDL_SCANCODE_W, false);
  fixture.key(SDL_SCANCODE_F11, false);
  fixture.button(false);
  EXPECT(fixture.input.mouse_state(&mouse) == 0 && mouse.buttons[0] == 0);
  count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 2 && events[0].data == 0 && events[1].data == 0);
  fixture.expect_no_keys();
}

// Ours (#781): clearing stale events must not turn physically held inputs into new game presses.
TEST(photo_view_focus_regain_gates_only_current_physical_holds) {
  PhotoViewFixture fixture;
  fixture.key(SDL_SCANCODE_W, true);
  fixture.button(true);
  fixture.key(SDL_SCANCODE_F11, true);
  fixture.input.photo_focus_state = [](bool* keys, uint32_t* buttons) {
    keys[SDL_SCANCODE_W] = keys[SDL_SCANCODE_F11] = true;
    *buttons = SDL_BUTTON_LMASK;
  };
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  fixture.pump.handle(focus);
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  fixture.pump.handle(focus);
  fixture.tap(SDL_SCANCODE_ESCAPE);
  fixture.eligible = false;
  fixture.key(SDL_SCANCODE_W, true, true);
  fixture.key(SDL_SCANCODE_F11, true, true);
  // SDL can synthesize non-repeat downs on reacquisition too.
  fixture.key(SDL_SCANCODE_W, true);
  fixture.key(SDL_SCANCODE_F11, true);
  fixture.button(true);
  fixture.expect_no_keys();
  platform::MouseState mouse{};
  EXPECT(fixture.input.mouse_state(&mouse) == 0 && mouse.buttons[0] == 0);
  fixture.key(SDL_SCANCODE_W, false);
  fixture.key(SDL_SCANCODE_F11, false);
  fixture.button(false);
  fixture.expect_no_keys();
  fixture.key(SDL_SCANCODE_W, true);
  fixture.key(SDL_SCANCODE_F11, true);
  fixture.button(true);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 2 && events[0].ofs == 0x11 && events[1].ofs == 0x57);
  EXPECT(fixture.input.mouse_state(&mouse) == 0 && mouse.buttons[0] == 0x80);
  fixture.expect_no_keys();
}

// Ours (#781): the observer must clear stale release suppression even before overlay dispatch.
TEST(photo_view_focus_loss_observer_clears_consumed_release_event) {
  PhotoViewFixture fixture;
  fixture.input.reserve_photo_key(0x11);
  fixture.pump.overlay_event = [](const SDL_Event& event) { return event.type == SDL_EVENT_KEY_UP; };
  fixture.key(SDL_SCANCODE_W, false); // consumed by a photo-independent overlay
  fixture.pump.overlay_event = {};
  fixture.input.reserve_photo_key(0x57);
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  fixture.input.observe_photo_input(focus);
  EXPECT(!fixture.input.photo_key_blocked(0x57));
  fixture.eligible = false;
  // Direct lifecycle dispatch has no preceding observer to reset a stale release flag.
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  fixture.input.on_event(focus);
  fixture.key(SDL_SCANCODE_W, true);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 1 && events[0].ofs == 0x11 && events[0].data == 0x80);
}

// Ours (#781): input sampled during an unfocused exit cannot override the next fresh sample.
TEST(photo_view_focus_regain_replaces_history_recorded_while_away) {
  PhotoViewFixture fixture;
  fixture.tap(SDL_SCANCODE_F11);
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  fixture.pump.handle(focus);
  fixture.key(SDL_SCANCODE_W, true);
  fixture.button(true);
  fixture.tap(SDL_SCANCODE_ESCAPE);
  fixture.input.photo_focus_state = [](bool* keys, uint32_t* buttons) {
    std::fill(keys, keys + SDL_SCANCODE_COUNT, false);
    *buttons = 0;
  };
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  fixture.pump.handle(focus);
  fixture.eligible = false;
  fixture.key(SDL_SCANCODE_W, true);
  fixture.key(SDL_SCANCODE_F11, true);
  fixture.button(true);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0);
  EXPECT(count == 2 && events[0].ofs == 0x11 && events[1].ofs == 0x57);
  platform::MouseState mouse{};
  EXPECT(fixture.input.mouse_state(&mouse) == 0 && mouse.buttons[0] == 0x80);
  fixture.expect_no_keys();
}

// Ours (#781): never-opened photo tracking cannot change ordinary focus recovery.
TEST(photo_view_never_opened_focus_does_not_gate_game_input) {
  PhotoViewFixture fixture;
  fixture.eligible = false;
  int physical_samples = 0;
  fixture.input.photo_focus_state = [&](bool*, uint32_t*) { ++physical_samples; };
  fixture.key(SDL_SCANCODE_W, true);
  fixture.button(true);
  platform::KeyEvent events[8]; uint32_t count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0 && count == 1);
  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  fixture.pump.handle(focus);
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  fixture.pump.handle(focus);
  fixture.key(SDL_SCANCODE_W, true);
  fixture.button(true);
  count = 8;
  EXPECT(fixture.input.keyboard_data(events, &count) == 0 && count == 1);
  platform::MouseState mouse{};
  EXPECT(fixture.input.mouse_state(&mouse) == 0 && mouse.buttons[0] == 0x80);
  EXPECT(physical_samples == 0);
}

// Ours (#781): exercise launch admission without launching multiplayer or a game window.
TEST(photo_view_cli_multiplayer_never_attaches_controller) {
  sdlfe::WatchArgs watch;
  EXPECT(sdlfe::photo_launch_allowed(watch, false, ""));
  EXPECT(!sdlfe::photo_launch_allowed(watch, true, ""));
  EXPECT(!sdlfe::photo_launch_allowed(watch, false, "127.0.0.1"));
  EXPECT(!sdlfe::photo_launch_allowed(watch, true, "127.0.0.1"));
  for (std::string sdlfe::WatchArgs::*path : {&sdlfe::WatchArgs::arena_path,
       &sdlfe::WatchArgs::replay_path, &sdlfe::WatchArgs::replay3d_path,
       &sdlfe::WatchArgs::benchmark_path}) {
    watch.*path = "authored launch";
    EXPECT(!sdlfe::photo_launch_allowed(watch, false, ""));
    (watch.*path).clear();
  }
}
