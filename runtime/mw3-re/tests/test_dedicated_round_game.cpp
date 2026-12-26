// Dedicated rounds through the real lobby, Load state, briefing and mission
// load, run headless on the player's game files with a scripted server.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fake_round_server.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zreader/zreader.h"
#include "mech3/app.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/briefing.h"
#include "mech3/dedicated_return_file.h"
#include "mech3/dedicated_round.h"
#include "mech3/mainmenu.h"
#include "mech3/mods_menu.h"
#include "mech3/mp_lobby.h"
#include "mech3/mp_version.h"
#include "mech3/options.h"
#include "mech3/pilot.h"
#include "platform/silent_sound.h"
#include "program_harness.h"

namespace {
using znet::DedicatedLoadOutcome;
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;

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
    zutl::mounts() = mounted;
  }
  void mission_cleanup(int32_t unload) override {
    ++cleanups;
    GameEngine::mission_cleanup(unload);
  }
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

  explicit RoundProgram(const char* write_dir) {
    zutl::mounts() = zutl::Mounts{};
    zutl::mount(MW3_GAME_DIR);
    zutl::set_write_dir(temp_dir(write_dir));
    reset();
    platform.window = &window, platform.alert = &alert, platform.clock = &clock;
    platform.movie_clock = &fast_movie_clock(), platform.screen = &screen;
    platform.sound = &sound, platform.files = &files;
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
    server.availability = {true, 3, znet::MatchAvailabilityReason::kUnknown};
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
      EXPECT(line.size() <= 38);  // what fits the chat's width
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
    pump.limit = 4000;
    pump.stop = [&] { return next == steps.size(); };
    app->run(pump);
    if (next < steps.size()) std::printf("  stuck before: %s\n", steps[next].name);
    EXPECT(next == steps.size());
    engine->on_present = nullptr;
  }

  static constexpr uint32_t kMultiplayerButton = 0x1173c;  // app_states.cpp's kButtonMulti
};

// What the pilot chose the last time they hosted a match, kept in their file.
void choose_hosting_rules() {
  mech3::MultiplayerGame* rules = mech3::current_pilot()->multiplayer();
  rules->x70 = 10, rules->x74 = 20.0f, rules->x90 = 1, rules->x94 = 2;
}
bool has_hosting_rules() {
  const mech3::MultiplayerGame* rules = mech3::current_pilot()->multiplayer();
  return rules->x70 == 10 && rules->x74 == 20.0f && rules->x90 == 1 && rules->x94 == 2;
}

constexpr const char* kIdleLine = "Waiting for the server to start a round.";
constexpr const char* kWaitingLine = "Loaded. Waiting for the server.";
}  // namespace

TEST(dedicated_round_game_two_rounds_and_a_load_ended_early) {
  if (!have_game()) return;
  RoundProgram game("dedicated_two_rounds");
  FakeRoundServer& server = game.server;
  game.then_join_from_the_main_menu();
  game.then("first lobby", game.lobby_says(kIdleLine), [&] {
    // The original start message never starts anything on a dedicated server.
    const uint8_t start_message[0x24] = {0x1e, 0, 0x24, 0, 2, 0, 0, 0};
    znet::dispatch(3, start_message, sizeof start_message);
    EXPECT(game.lobby()->start_pending == 0);
    // A map this client does not play is refused from the lobby.
    server.begin(1, kC2mp1);
    choose_hosting_rules();
  });
  game.then("refused map", [&] { return server.answers.size() == 1; }, [&] {
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kWrongMap && game.engine->loads == 0);
    server.begin(2);
  });
  for (int round = 1; round <= 2; ++round) {
    const size_t answers = static_cast<size_t>(round) + 1;
    game.then("loaded", game.briefing_says(kWaitingLine), [&game, &server, answers] {
      game.expect_held(answers);
      server.status.phase = DedicatedRoundPhase::kActive;
    });
    game.then("active", game.briefing_says("Round active."), [&game, answers] {
      game.expect_held(answers);
      // L launches and M opens the lab in the original briefing.
      zin::state().keys[0x26].state = zin::state().keys[0x32].state = 1;
    });
    game.then("after L and M", game.briefing_says("Round active."), [&game, &server, answers] {
      zin::state().keys[0x26].state = zin::state().keys[0x32].state = 0;
      mech3::briefing_screen()->launch();
      game.expect_held(answers);
      server.end(DedicatedRoundEnd::kOperator);
    });
    game.then("back", game.lobby_says("Round ended by the server."), [&game, &server, round] {
      EXPECT(game.engine->loads == round && game.engine->cleanups == round);
      EXPECT(znet::is_dedicated_session() && mech3::missions().done == 0);
      EXPECT(has_hosting_rules());
      server.begin(static_cast<uint64_t>(round) + 2);
      if (round == 2) {
        // The third round ends while this client is still loading.
        server.on_answer = [&server] { server.end(DedicatedRoundEnd::kDeadline); };
      }
    });
  }
  game.then("ended early", game.lobby_says("Round ended. Loading took too long."), [&] {
    EXPECT(server.answers.size() == 4 && server.answers.back() == DedicatedLoadOutcome::kLoaded);
    EXPECT(game.engine->loads == 3 && game.engine->cleanups == 3);
    // Over before this client began: answered, not loaded.
    server.on_answer = nullptr;
    server.begin(5);
    server.end(DedicatedRoundEnd::kPilotLeft);
  });
  game.then("never began", [&] { return server.answers.size() == 5; }, [&] {
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoadFailed);
    EXPECT(game.engine->loads == 3);
  });
  game.run();
  EXPECT(game.boxes.empty() && server.game_messages_sent == 0);
}

TEST(dedicated_round_game_failed_loads_then_a_good_one) {
  if (!have_game()) return;
  RoundProgram game("dedicated_failed_load");
  FakeRoundServer& server = game.server;
  game.then_join_from_the_main_menu();
  // The first fails before anything is loaded, the second once the map's
  // script has run: c1's world is there but empty.
  const std::string empty_world = temp_dir("dedicated_empty_world");
  std::filesystem::create_directories(empty_world + "/zbd/c1");
  std::ofstream(empty_world + "/zbd/c1/gamez.zbd").close();
  game.then("lobby", game.lobby_says(kIdleLine), [&] {
    game.engine->break_next_load = [] { zutl::mounts() = zutl::Mounts{}; };
    server.begin(1);
  });
  const auto says_missing = [&](const std::string& what) {
    return [&game, what] {
      const std::string line = game.lobby_line();
      return line.find("This map could not be loaded: its " + what) == 0;
    };
  };
  game.then("no script", says_missing("script"), [&] {
    EXPECT(server.answers.size() == 1);
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoadFailed);
    EXPECT(game.boxes.empty() && mech3::missions().done == 0);
    server.end(DedicatedRoundEnd::kPilotLoadFailed);
    game.engine->break_next_load = [empty_world] {
      zutl::mounts() = zutl::Mounts{};
      zutl::mount(empty_world);
      zutl::mount(MW3_GAME_DIR);
    };
    server.begin(2);
  });
  game.then("no world", says_missing("world"), [&] {
    EXPECT(server.answers.size() == 2);
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoadFailed);
    server.end(DedicatedRoundEnd::kPilotLoadFailed);
    server.begin(3);
  });
  game.then("loaded", game.briefing_says(kWaitingLine), [&] {
    game.expect_held(3);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.then("back", game.lobby_says("Round ended by the server."), [] {});
  game.run();
  EXPECT(game.boxes.empty());
}

TEST(dedicated_round_game_server_lost_rejoined_and_left) {
  if (!have_game()) return;
  RoundProgram game("dedicated_lost_server");
  FakeRoundServer& server = game.server;
  game.then_join_from_the_main_menu();
  game.then("lobby", game.lobby_says(kIdleLine), [&] { server.begin(1); });
  game.then("loaded", game.briefing_says(kWaitingLine), [&] {
    server.can_return = false;
    server.lose_server();
  });
  game.then("told", [&] { return !game.boxes.empty(); }, [&] {
    EXPECT(game.boxes.size() == 1);
    EXPECT(game.boxes[0] == "Connection to the dedicated server was lost.");
    EXPECT(!znet::session().open && game.engine->cleanups == 1);
    // A restarted server numbers its rounds from 1 again.
    game.join();
    game.engine->replace_state(2);
  });
  game.then("rejoined", game.lobby_says(kIdleLine), [&] { server.begin(1); });
  game.then("loaded again", game.briefing_says(kWaitingLine), [&] {
    game.expect_held(2);
    mech3::briefing_screen()->abort_btn.on_left_up();  // Leave the server
  });
  const auto at_main = [&] {
    return game.app->current() == &mech3::states().main && !mech3::briefing_screen();
  };
  game.then("left", at_main, [&] {
    EXPECT(!znet::session().open && !znet::session().initialised);
    EXPECT(game.engine->loads == 2 && game.engine->cleanups == 2);
    EXPECT(!mech3::dedicated_round_is_held());
  });
  game.run();
  EXPECT(game.boxes.size() == 1);
}

TEST(dedicated_round_game_stays_in_the_arena_and_comes_back) {
  if (!have_game()) return;
  RoundProgram game("dedicated_comes_back");
  FakeRoundServer& server = game.server;
  constexpr const char* kLostLine = "Connection lost. Reconnecting...";
  game.then_join_from_the_main_menu();
  game.then("lobby", game.lobby_says(kIdleLine), [&] { server.begin(1); });
  game.then("loaded", game.briefing_says(kWaitingLine), [&] {
    server.status.phase = DedicatedRoundPhase::kActive;
    server.lose_server();
  });
  game.then("told of the loss", game.briefing_says(kLostLine), [&] {
    game.expect_held(1);  // the arena, with its way out
    EXPECT(game.engine->run_while_inactive());
    server.take_back(1);
  });
  game.then("back", game.briefing_says(kWaitingLine), [&] {
    game.expect_held(2);
    EXPECT(game.engine->loads == 1 && game.engine->cleanups == 0);
    server.lose_server();
  });
  game.then("lost again", game.briefing_says(kLostLine), [&] { server.take_as_newcomer(2); });
  // The round is over, but the server is there: its lobby, without a message box.
  const char* const over = "That round is over. Waiting for the next one.";
  game.then("lobby again", game.lobby_says(over), [&] { server.begin(1); });
  game.then("next round", game.briefing_says(kWaitingLine), [&] { server.lose_server(); });
  game.then("lost for good", game.briefing_says(kLostLine), [&] {
    EXPECT(game.engine->loads == 2 && game.engine->cleanups == 1);
    mech3::briefing_screen()->abort_btn.on_left_up();  // Leave the server
  });
  const auto at_main = [&] {
    return game.app->current() == &mech3::states().main && !mech3::briefing_screen();
  };
  game.then("left", at_main, [&] {
    EXPECT(!znet::session().open && !mech3::dedicated_round_is_held());
    EXPECT(mech3::load_dedicated_return_key("test") == znet::DedicatedReturnKey{});
  });
  game.run();
  EXPECT(game.boxes.empty());
}

// A game hosted by a player is not a dedicated round: its briefing launches
// the player's mech by itself, as before.
TEST(dedicated_round_game_player_hosted_match_still_launches) {
  if (!have_game()) return;
  znet::Hub hub;
  RoundProgram game("dedicated_player_hosted");
  game.transport = hub.endpoint();
  game.then_open_the_lobby([] {
    znet::SessionDesc desc;
    desc.name = "Mine", desc.max_players = 4, desc.user[1] = mech3::kGameVersion;
    EXPECT(znet::host_session(desc, "Beta") && !znet::is_dedicated_session());
  });
  game.then("lobby", [&] { return game.lobby() != nullptr; }, [&] {
    EXPECT(!game.engine->run_while_inactive());
    game.lobby()->lock_mech();
    game.lobby()->start();
  });
  const auto in_mission = [&] { return game.app->current() == &mech3::states().core; };
  game.then("mission", in_mission, [&] {
    mech3::LaunchedMech mech;
    EXPECT(mech3::launched_mech(&mech) && mech3::program_net_running());
    EXPECT(game.engine->loads == 1 && game.server.answers.empty());
    EXPECT(mech3::program_net_game_over());
  });
  game.then("lobby again", [&] { return game.lobby() != nullptr; }, [&] {
    EXPECT(!mech3::program_net_running());
    game.engine->network_set(0);
  });
  game.run();
}
