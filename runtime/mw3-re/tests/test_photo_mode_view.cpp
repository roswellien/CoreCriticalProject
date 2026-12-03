// Ours (#781): authored event routing, camera input and capture-frame text checks.
#include "check.h"
#include "frontend/sdl/photo_mode_view.h"
#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sdl_render3d.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app_engine.h"
#include "mech3/app_states.h"

#include <filesystem>
#include <fstream>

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
  void viewport(int* x, int* y, int* width, int* height) const override {
    *x = *y = 0; *width = 1280; *height = 720;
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
