#pragma once
// The whole client joined to a scripted dedicated server (fake_round_server.h),
// run headless on the player's game files. For the tests of dedicated rounds.
#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fake_round_server.h"
#include "gamez/zreader/zreader.h"
#include "mech3/app.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/briefing.h"
#include "mech3/dedicated_mech_lab.h"
#include "mech3/dedicated_round.h"
#include "mech3/mainmenu.h"
#include "mech3/mods_menu.h"
#include "mech3/mp_lobby.h"
#include "mech3/options.h"
#include "mech3/pilot.h"
#include "platform/render3d.h"
#include "platform/silent_sound.h"
#include "program_harness.h"

using znet::DedicatedLoadOutcome;

// Counts what must happen once a round, and can break one load.
struct RoundEngine : mech3::GameEngine {
  using mech3::GameEngine::GameEngine;
  int loads = 0;
  int cleanups = 0;
  std::function<void()> break_next_load;  // changes the mounted files for one load

  void missions_start(uint32_t list) override {
    ++loads;
    // The briefing cannot look loaded before its own load has run.
    const mech3::BriefingScreen* briefing = mech3::briefing_screen();
    EXPECT(briefing && !briefing->loaded);
    const zutl::Mounts mounted = zutl::mounts();
    if (break_next_load) break_next_load();
    break_next_load = nullptr;
    GameEngine::missions_start(list);
    // Set, it would end an unattended game; the return to the lobby clears it.
    EXPECT(!mission_launch_refused_exit());
    zutl::mounts() = mounted;
  }
  void mission_cleanup(int32_t unload) override {
    ++cleanups;
    GameEngine::mission_cleanup(unload);
  }
};

// A renderer that draws nothing and can refuse a mission's gameplay views.
// A keyboard whose keys the test presses.
struct ScriptedKeyboard : platform::Input {
  static constexpr int32_t kNotAcquired = static_cast<int32_t>(0x8007000c);  // DIERR_NOTACQUIRED
  std::vector<platform::KeyEvent> queue;
  uint32_t time = 0;

  void key(uint32_t code, bool is_down) {
    ++time;
    queue.push_back({code, is_down ? 0x80u : 0u, time, time});
  }
  bool open(Device) override { return true; }
  void close(Device) override {}
  int32_t acquire(Device) override { return 0; }
  int32_t unacquire(Device) override { return 0; }
  int32_t keyboard_data(platform::KeyEvent* out, uint32_t* count) override {
    *count = std::min<uint32_t>(*count, static_cast<uint32_t>(queue.size()));
    std::copy(queue.begin(), queue.begin() + *count, out);
    queue.erase(queue.begin(), queue.begin() + *count);
    return 0;
  }
  int32_t mouse_state(platform::MouseState*) override { return kNotAcquired; }
  int32_t joystick_state(platform::JoyState*) override { return kNotAcquired; }
};

struct RefusingRenderer : platform::Render3D {
  int refusals_left = 0;
  bool has_lost_views = false;  // until the mission is unloaded

  bool mission_targets_unusable() const noexcept override { return has_lost_views; }
  platform::MissionAdmission prepare_mission_scene(const platform::MissionIdentity&,
                                                   bool world_loaded, uint32_t, uint32_t) override {
    if (!world_loaded) has_lost_views = false;
    if (!world_loaded || refusals_left == 0) return platform::MissionAdmission::kReady;
    --refusals_left;
    return platform::MissionAdmission::kOutOfVideoMemory;
  }
  int32_t create_texture(int, int, const uint8_t*, uint8_t) override { return 1; }
  void release_texture(int32_t) override {}
  void update_texture(int32_t, int, int, const uint8_t*) override {}
  void set_viewport(int, int, int, int) override {}
  void clear(bool, uint8_t, uint8_t, uint8_t) override {}
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive, const platform::TLVertex*, int,
            const platform::DrawState&) override {}
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void present() override {}
};

// The whole program with a pilot, joined to the scripted server. Each step
// waits, frame by frame, until its condition holds, then acts once.
struct RoundProgram {
  struct Step {
    const char* name;
    std::function<bool()> is_ready;
    std::function<void()> act;
  };
  SavedMounts keep;
  FakeRoundServer server;
  znet::Transport* transport = &server;
  FakeWindow window;
  FakeAlert alert;
  FakeClock clock;
  FakeScreen screen;
  platform::SilentSoundOutput sound;
  mech3::MountFiles files;
  mech3::Platform platform;
  std::vector<std::string> boxes;
  std::unique_ptr<RoundEngine> engine;
  std::unique_ptr<mech3::Mech3App> app;
  std::vector<Step> steps;
  int max_passes = 4000;  // of the message loop, before the run counts as stuck

  explicit RoundProgram(const char* write_dir, platform::Render3D* renderer = nullptr,
                        platform::Input* input = nullptr) {
    platform.input = input;
    zutl::mounts() = zutl::Mounts{};
    zutl::mount(MW3_GAME_DIR);
    zutl::set_write_dir(temp_dir(write_dir));
    reset();
    platform.window = &window, platform.alert = &alert, platform.clock = &clock;
    platform.movie_clock = &fast_movie_clock(), platform.screen = &screen;
    platform.sound = &sound, platform.files = &files, platform.render = renderer;
    platform.network_open = [this] { return transport; };
    engine = std::make_unique<RoundEngine>(platform, "mech3.exe -nofmv");
    engine->quiet = true;
    engine->on_message_box = [this](int32_t, int32_t, int32_t) {
      boxes.push_back(engine->last_box_text);
      return 1u;
    };
    app = std::make_unique<mech3::Mech3App>(engine.get());
    mech3::set_app(app.get());
    EXPECT(app->init_instance());
  }
  ~RoundProgram() {
    mech3::missions().cleanup(false);
    app->stop_game();
    app->exit_instance();
    mech3::set_app(nullptr);
    app.reset();
    engine.reset();
    zrdr::close_archives(true);
    reset();
  }
  static void reset() {
    znet::session() = znet::Session{};
    mech3::dedicated_round_forget();
    mech3::reset_states();
    reset_process_state();
    mech3::missions() = mech3::Missions{};
    mech3::mech_types_forget();
    mech3::options() = mech3::Options{};
    // An editor test asks for the MODS screen at the next main menu.
    mech3::mods_menu_reopen() = false;
  }

  void join() {
    server.availability = {true, znet::kDedicatedRoundProtocol,
                           znet::MatchAvailabilityReason::kUnknown};
    mech3::offer_dedicated_mech();  // as ConnectScreen::join
    EXPECT(znet::join_session("test", "Beta") && znet::is_dedicated_session());
    EXPECT(engine->run_while_inactive());
  }
  void then(const char* name, std::function<bool()> is_ready, std::function<void()> act) {
    steps.push_back({name, std::move(is_ready), std::move(act)});
  }
  // The first step: at the main menu, into the server's lobby (or another).
  void then_join_from_the_main_menu() {
    then_open_the_lobby([this] { join(); });
  }
  void then_open_the_lobby(std::function<void()> open_session) {
    const auto at_main = [this] {
      return app->current() == &mech3::states().main && mech3::main_menu();
    };
    then("main menu", at_main, [this, open_session] {
      mech3::current_pilot() = mech3::create_pilot("Beta");
      engine->pilot_chosen(mech3::current_pilot());
      engine->network_set(1);
      open_session();
      engine->vcall(engine->peek32(0x609854) + kMultiplayerButton, 0x30, {});
    });
  }
  mech3::LobbyScreen* lobby() const {
    return mech3::briefing_screen() ? nullptr : mech3::lobby_screen();
  }
  std::string lobby_line() const {
    const mech3::LobbyScreen* screen_now = lobby();
    if (!screen_now) return {};
    std::string text;
    for (const std::string& line : screen_now->chat_log.history) {
      EXPECT(line.size() <= 38);                                       // what fits the chat's width
      if (line.find_first_not_of(' ') == std::string::npos) continue;  // the empty log's own
      if (!text.empty()) text += ' ';
      text += line;
    }
    return text;
  }
  std::function<bool()> lobby_says(const std::string& text) {
    return [this, text] { return lobby_line() == text; };
  }
  std::function<bool()> briefing_says(const std::string& text) {
    return [text] {
      mech3::BriefingScreen* briefing = mech3::briefing_screen();
      return briefing && briefing->loaded && text == briefing->round_text.text;
    };
  }
  // An empty, held arena: nothing launched and nothing said to other players.
  void expect_held(size_t answers) {
    mech3::BriefingScreen* briefing = mech3::briefing_screen();
    EXPECT(server.answers.size() == answers);
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoaded);
    EXPECT(mech3::missions().loaded && !mech3::missions().failed);
    mech3::LaunchedMech mech;
    EXPECT(!mech3::launched_mech(&mech) && !mech3::program_net_running());
    EXPECT(server.game_messages_sent == 0);
    EXPECT((briefing->launch_btn.flags & ztwod::kHidden) && !briefing->launch_btn.enabled);
    EXPECT(!(briefing->abort_btn.flags & ztwod::kHidden) && briefing->abort_btn.enabled);
    EXPECT(!briefing->abort_btn.help.empty() &&
           std::string(briefing->abort_btn.help[0]->text) == "Leave the server");
  }
  void run() {
    size_t next = 0;
    engine->on_present = [&](int) {
      if (next < steps.size() && steps[next].is_ready()) steps[next++].act();
    };
    CountingPump pump;
    pump.limit = max_passes;
    pump.stop = [&] { return next == steps.size(); };
    app->run(pump);
    if (next < steps.size()) {
      std::printf("  stuck before: %s; the lobby says: %s\n", steps[next].name,
                  lobby_line().c_str());
    }
    EXPECT(next == steps.size());
    engine->on_present = nullptr;
  }

  static constexpr uint32_t kMultiplayerButton = 0x1173c;  // app_states.cpp's kButtonMulti
};
