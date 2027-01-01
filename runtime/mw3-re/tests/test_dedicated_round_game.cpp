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
#include "mech3/dedicated_loadout.h"
#include "mech3/dedicated_map_text.h"
#include "mech3/dedicated_return_file.h"
#include "mech3/dedicated_round.h"
#include "mech3/lab_screen.h"
#include "mech3/mainmenu.h"
#include "mech3/mech_config.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"
#include "mech3/mods_menu.h"
#include "mech3/mp_lobby.h"
#include "mech3/mp_version.h"
#include "mech3/options.h"
#include "mech3/pilot.h"
#include "platform/render3d.h"
#include "platform/silent_sound.h"
#include "program_harness.h"
#include "round_program.h"

namespace {
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;

// What the pilot chose the last time they hosted a match, kept in their file.
void choose_hosting_rules() {
  mech3::MultiplayerGame* rules = mech3::current_pilot()->multiplayer();
  rules->x70 = 10, rules->x74 = 20.0f, rules->x90 = 1, rules->x94 = 2;
  rules->b8c = 0;  // no respawn, unlike the server's rules
}
bool has_hosting_rules() {
  const mech3::MultiplayerGame* rules = mech3::current_pilot()->multiplayer();
  return rules->x70 == 10 && rules->x74 == 20.0f && rules->x90 == 1 && rules->x94 == 2 &&
         rules->b8c == 0;
}

constexpr const char* kIdleLine = "Waiting for the server to start a round.";
constexpr const char* kWaitingLine = "Loaded. Waiting for the server.";

std::string first_map_name() { return mech3::dedicated_map_name(mech3::kDedicatedMaps[0]); }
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
    server.begin(1, kNoSuchMap);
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

TEST(dedicated_round_game_lobby_names_every_next_map) {
  if (!have_game()) return;
  struct MapLine {
    uint32_t key;
    std::string text;
  };
  const std::vector<MapLine> maps = {
      {0x100, "BEACHHEAD Medium, recommended for 8"},
      {0x200, "RIVER VALLEY Medium, recommended for 8"},
      {0x101, "LAKE BED Medium, recommended for 8"},
      {0x201, "THE VILLA Medium, recommended for 8"},
      {0x102, "DROPSHIP Large, recommended for 16"},
      {0x202, "PYRAMIDS Medium, recommended for 8"},
      {0x302, "DURGAN CITY Medium, recommended for 8"},
      {0x402, "SPACEPORT Large, recommended for 16"},
      {0x103, "TRAIN STATION Large, recommended for 16"},
      {0x203, "THE GORGE XL, recommended for 24"},
  };
  RoundProgram game("dedicated_next_maps");
  FakeRoundServer& server = game.server;
  game.then_join_from_the_main_menu();
  game.then("no map yet", game.lobby_says(kIdleLine),
            [&] { server.lobby.next_map_key = maps[0].key; });
  for (size_t i = 0; i < maps.size(); ++i) {
    const std::string line = std::string(kIdleLine) + " Next map: " + maps[i].text;
    game.then(maps[i].text.c_str(), game.lobby_says(line), [&server, &maps, i] {
      const bool is_last = i + 1 == maps.size();
      server.lobby.next_map_key = is_last ? maps[0].key : maps[i + 1].key;
    });
  }
  // A round on one of the maps whose own files the lobby has read for its name.
  game.then("first again", game.lobby_says(std::string(kIdleLine) + " Next map: " + maps[0].text),
            [&] {
              server.lobby = {};
              server.begin(1, 0x302);
            });
  game.then("loaded", game.briefing_says(kWaitingLine), [&] {
    game.expect_held(1);
    server.end(DedicatedRoundEnd::kServerWorldFailed);
    server.lobby.next_map_key = maps[7].key;
  });
  game.then("back",
            game.lobby_says("The server could not load DURGAN CITY. Next map: " + maps[7].text),
            [] {});
  game.run();
  EXPECT(game.boxes.empty());
}

namespace {
bool is_shown(const ztwod::Text& text) { return (text.flags & ztwod::kHidden) == 0; }

std::string player_line(const mech3::LobbyScreen& lobby, size_t index) {
  const bool has_line = index < lobby.players_list.items.size();
  return has_line ? std::string(lobby.players_list.items[index]->text) : "";
}
}  // namespace

TEST(dedicated_round_game_lobby_shows_ready_the_timer_and_the_loads) {
  if (!have_game()) return;
  RoundProgram game("dedicated_lobby_start");
  FakeRoundServer& server = game.server;
  server.roster = {{1, "Alpha", "Alpha"}, {2, "Beta", "Beta"}};
  constexpr int32_t kReadyButton = 0x15;
  const auto press_ready = [&game](bool is_wanted) {
    game.lobby()->ready_box.set_checked(is_wanted ? 1 : 0);
    game.lobby()->on_button(kReadyButton, 0, 0);
  };
  game.then_join_from_the_main_menu();
  game.then("no timer yet", game.lobby_says(kIdleLine), [&] {
    EXPECT(!game.lobby()->ready_box.enabled && !is_shown(game.lobby()->round_start.line));
    press_ready(true);
    EXPECT(server.ready_presses.empty() && !game.lobby()->ready_box.checked);
    server.lobby.min_players = 2;
    server.lobby.players = {{2, {}}};
  });
  const auto start_line_is = [&game](const std::string& text) {
    return [&game, text] {
      const mech3::LobbyScreen* lobby = game.lobby();
      return lobby && is_shown(lobby->round_start.line) && text == lobby->round_start.line.text;
    };
  };
  const auto warning_is = [&game](const std::string& text) {
    return [&game, text] {
      const mech3::LobbyScreen* lobby = game.lobby();
      if (!lobby || !is_shown(lobby->round_start.warning)) return false;
      return text == lobby->round_start.warning.text;
    };
  };
  game.then("one missing", start_line_is("Waiting for 1 more player"), [&] {
    EXPECT(game.lobby()->ready_box.enabled);
    EXPECT(game.lobby_line() == "The round starts sooner if all are READY.");
    server.lobby.players = {{1, znet::DedicatedLobbyActivity::kReady}, {2, {}}};
    server.lobby.is_timer_running = true;
    server.lobby.ms_left = 42500;
  });
  game.then("timer", start_line_is("Round starts in 43 s"), [&] {
    EXPECT(player_line(*game.lobby(), 0) == "Alpha Ready!");
    EXPECT(player_line(*game.lobby(), 1) == "Beta");
    EXPECT(!is_shown(game.lobby()->round_start.warning));
    EXPECT(game.lobby()->round_start.warned_second() == 0);
    press_ready(true);
    server.lobby.ms_left = 4800;
  });
  game.then("warning", warning_is("Starts in 5"), [&] {
    EXPECT(server.ready_presses == std::vector<bool>{true});
    EXPECT(game.engine->sound_find("menu_select") != 0);  // the warning is not silent
    EXPECT(game.lobby()->ready_box.checked && game.lobby()->round_start.warned_second() == 5);
    EXPECT(player_line(*game.lobby(), 1) == "Beta Ready!");
    EXPECT(!is_shown(game.lobby()->round_start.line));
    server.lobby.ms_left = 3900;
  });
  game.then("next second", warning_is("Starts in 4"), [&] {
    EXPECT(game.lobby()->round_start.warned_second() == 4);
    // Taken back, but the server does not hear of it: the box follows it again.
    server.takes_ready = false;
    press_ready(false);
    game.lobby()->update(0.1f);
    EXPECT(!game.lobby()->ready_box.checked);
    game.lobby()->update(5.0f);
    EXPECT(game.lobby()->ready_box.checked);
    server.takes_ready = true;
    press_ready(false);
    server.lobby.ms_left = 30000;
  });
  game.then("taken back", start_line_is("Round starts in 30 s"), [&] {
    EXPECT(!game.lobby()->ready_box.checked && game.lobby()->round_start.warned_second() == 0);
    EXPECT(!is_shown(game.lobby()->round_start.warning));
    server.lobby = {};
    server.begin(1);
    using Stage = znet::DedicatedLoadStage;
    server.status.pilot_loads = {{1, Stage::kLoading, 40}, {2, Stage::kLoaded, 100}};
  });
  game.then("other still loads", game.briefing_says("1 of 2 players loaded."), [&] {
    server.status.pilot_loads[0].stage = znet::DedicatedLoadStage::kNotAwaited;
  });
  game.then("other given up", game.briefing_says(kWaitingLine),
            [&] { server.end(DedicatedRoundEnd::kOperator); });
  game.then("back", game.lobby_says("Round ended by the server."), [&] {
    EXPECT(!game.lobby()->ready_box.enabled && !game.lobby()->ready_box.checked);
    EXPECT(!is_shown(game.lobby()->round_start.line));
    EXPECT(!is_shown(game.lobby()->round_start.warning));
  });
  game.run();
  EXPECT(game.boxes.empty() && server.game_messages_sent == 0);
}

namespace {
constexpr int32_t kMechLabButton = 10;
constexpr int32_t kBlackHawk = 2, kNewPilotsMech = 3, kMadCat = 9, kStrider = 14;

// The lab as a player uses it: a chassis from its list, and ACCEPT.
struct LabUser {
  RoundProgram& game;

  void open() const { game.lobby()->on_button(kMechLabButton, 0, 0); }
  std::function<bool()> is_open() const {
    return [this] { return game.app->current() == &mech3::states().lab && screen() != nullptr; };
  }
  mech3::LabScreen* screen() const {
    return game.engine->lab_screen(mech3::states().lab.lab_screen_);
  }
  void choose_chassis(int32_t roster) const {
    mech3::states().lab.set_mech(roster);
    screen()->refresh();
  }
  void press_accept() const {
    constexpr int32_t kAcceptPage = 6;
    screen()->on_button(kAcceptPage, 0, 0);
  }
  size_t chassis_count() const { return screen()->chassis.items.size(); }
  size_t variant_count() const { return screen()->configs.items.size(); }
  const mech3::GameSlot& slot() const { return mech3::current_pilot()->multiplayer()->slot; }
};
}  // namespace

TEST(dedicated_round_game_lab_changes_the_mech) {
  if (!have_game()) return;
  RoundProgram game("dedicated_lab");
  FakeRoundServer& server = game.server;
  const LabUser lab{game};
  server.roster = {{1, "Alpha", "Alpha"}, {2, "Beta", "Beta"}};
  server.lobby.min_players = 2;
  server.lobby.players = {{1, {}}, {2, {}}};
  game.then_join_from_the_main_menu();
  const auto lab_can_be_used = [&] {
    return game.lobby() != nullptr && game.lobby()->mechlab_btn.enabled != 0;
  };
  game.then("lobby", lab_can_be_used, [&] {
    EXPECT(server.mech_choices.back() == *mech3::stock_loadout(kNewPilotsMech, 0));
    EXPECT(std::string(game.lobby()->own_mech_line.text).rfind("Your mech: Bushwacker", 0) == 0);
    game.lobby()->ready_box.set_checked(1);
    game.lobby()->on_button(0x15, 0, 0);
  });
  game.then("ready", [&] { return !lab_can_be_used(); }, [&] {
    lab.open();  // too late: whoever is ready has chosen
    game.lobby()->ready_box.set_checked(0);
    game.lobby()->on_button(0x15, 0, 0);
  });
  game.then("not ready", lab_can_be_used, [&] {
    server.lobby.players[0].activity = znet::DedicatedLobbyActivity::kInMechLab;
  });
  const auto other_is_in_lab = [&] {
    return player_line(*game.lobby(), 0) == "Alpha In MechLab";
  };
  game.then("the other is in the lab", other_is_in_lab, [&] { lab.open(); });
  game.then("lab", lab.is_open(), [&] {
    EXPECT(server.lobby.players[1].activity == znet::DedicatedLobbyActivity::kInMechLab);
    EXPECT(mech3::states().lab.flag_ == 0);
    constexpr size_t kAllChassis = 18;  // without the Elemental
    EXPECT(lab.chassis_count() == kAllChassis);
    lab.choose_chassis(kBlackHawk);
    EXPECT(lab.variant_count() > 1);
    lab.press_accept();
  });
  game.then("lobby again", lab_can_be_used, [&] {
    EXPECT(server.mech_choices.back() == *mech3::stock_loadout(kBlackHawk, 0));
    EXPECT(server.lobby.players[1].activity == znet::DedicatedLobbyActivity::kNotReady);
  });
  // The lobby is first drawn before it has heard that the lab is closed.
  game.then("a frame later", lab_can_be_used, [&] { lab.open(); });
  // A round takes the pilot out of the lab, with the mech that was accepted last.
  const auto choices_before = std::make_shared<size_t>(0);
  game.then("lab again", lab.is_open(), [&, choices_before] {
    *choices_before = server.mech_choices.size();
    lab.choose_chassis(kStrider);
    EXPECT(lab.slot().mech == kStrider);
    server.begin(1);
  });
  game.then("loaded", game.briefing_says(kWaitingLine), [&, choices_before] {
    EXPECT(server.mech_choices.size() == *choices_before);
    EXPECT(lab.slot().mech == kBlackHawk && lab.slot().config != nullptr);
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.then("after the round", lab_can_be_used, [&] { lab.open(); });
  game.then("connection lost in the lab", lab.is_open(), [&] {
    server.can_return = false;
    server.lose_server();
  });
  game.then("told", [&] { return !game.boxes.empty(); }, [&] {
    EXPECT(game.boxes[0] == "Connection to the dedicated server was lost.");
    EXPECT(!mech3::dedicated_lab_is_open());
    EXPECT(mech3::lobby_screen() == nullptr || !mech3::lobby_screen()->chat_edit.focus);
  });
  game.run();
  EXPECT(server.game_messages_sent == 0);
}

TEST(dedicated_round_game_lab_keeps_the_servers_rules) {
  if (!have_game()) return;
  RoundProgram game("dedicated_lab_rules");
  FakeRoundServer& server = game.server;
  const LabUser lab{game};
  server.rules_for_mechs->max_tons = 60;
  server.rules_for_mechs->allows_custom = false;
  server.rules_for_mechs->stock_variants = {{kBlackHawk, 1}, {kStrider, 0}, {kStrider, 2},
                                            {kMadCat, 0}};
  game.then_open_the_lobby([&] {
    mech3::current_pilot()->multi->slot.mech = kMadCat;
    game.join();
  });
  const auto lab_can_be_used = [&] {
    return game.lobby() != nullptr && game.lobby()->mechlab_btn.enabled != 0;
  };
  game.then("lobby", lab_can_be_used, [&] {
    EXPECT(lab.slot().mech == kBlackHawk);  // instead of the Mad Cat, which is too heavy
    EXPECT(server.mech_choices.back() == *mech3::stock_loadout(kBlackHawk, 1));
  });
  const std::string told = std::string(kIdleLine) + " Your mech was changed, because it is " +
                           "heavier than this server allows.";
  game.then("told", game.lobby_says(told), [&] { lab.open(); });
  game.then("lab", lab.is_open(), [&] {
    EXPECT(mech3::states().lab.flag_ == 1 && lab.chassis_count() == 2);
    EXPECT(lab.variant_count() == 1);
    lab.choose_chassis(kStrider);
    EXPECT(lab.variant_count() == 2);
    // As if the lab had let through a change.
    mech3::GameSlot& slot = mech3::current_pilot()->multiplayer()->slot;
    slot.config->armor_tons += 1.0f;
    lab.press_accept();
    const std::string message = lab.screen()->message.text;
    EXPECT(message.rfind("Not allowed: ", 0) == 0);
    lab.choose_chassis(kBlackHawk);
    lab.choose_chassis(kStrider);
    lab.press_accept();
  });
  game.then("accepted", game.lobby_says(kIdleLine), [&] {
    EXPECT(server.mech_choices.back() == *mech3::stock_loadout(kStrider, 0));
    // As after a restart of the server.
    server.rules_for_mechs->stock_variants = {{kBlackHawk, 1}};
  });
  const std::string told_again = std::string(kIdleLine) +
                                 " Your mech was changed, because this server does not allow " +
                                 "this variant.";
  game.then("other rules", game.lobby_says(told_again), [&] {
    EXPECT(server.mech_choices.back() == *mech3::stock_loadout(kBlackHawk, 1));
  });
  game.run();
  EXPECT(game.boxes.empty());
}

TEST(dedicated_round_game_lab_saves_a_variant) {
  if (!have_game()) return;
  RoundProgram game("dedicated_lab_save");
  FakeRoundServer& server = game.server;
  const LabUser lab{game};
  constexpr int32_t kSaveButton = 16;
  // Name and owner of each variant that the game knows for the new pilot's chassis.
  const auto variants = [] {
    std::vector<std::pair<std::string, bool>> all;
    for (const mech3::Config* variant : mech3::mech_dfn(kNewPilotsMech)->configs->configs) {
      all.emplace_back(variant->name, variant->player_made != 0);
    }
    return all;
  };
  std::vector<std::pair<std::string, bool>> stock_only;
  // A weapon in no group, as a click on it in the lab makes it.
  const auto change_and_save = [&] {
    mech3::Config* config = mech3::current_pilot()->multiplayer()->slot.config;
    for (mech3::ConfigItem* item : config->items) {
      if (item->kind() == 1) item->group = -1;
    }
    config->modified = 1;
    lab.screen()->on_button(kSaveButton, 0, 0);
    EXPECT(lab.screen()->config_edit.x38c != 0 && variants().size() == stock_only.size() + 1);
  };
  game.then_join_from_the_main_menu();
  const auto lab_can_be_used = [&] {
    return game.lobby() != nullptr && game.lobby()->mechlab_btn.enabled != 0;
  };
  game.then("lobby", lab_can_be_used, [&] {
    stock_only = variants();
    lab.open();
  });
  game.then("lab", lab.is_open(), [&] {
    EXPECT(mech3::weapon_weight(0, mech3::kInnerSphere) > 0.0f);  // before any map was loaded
    change_and_save();
    server.begin(1);  // while the copy still waits for its name
  });
  game.then("loaded", game.briefing_says(kWaitingLine), [&] {
    EXPECT(variants() == stock_only);
    EXPECT(server.mech_choices.back() == *mech3::stock_loadout(kNewPilotsMech, 0));
    server.end(DedicatedRoundEnd::kOperator);
  });
  game.then("lobby again", lab_can_be_used, [&] { lab.open(); });
  game.then("lab again", lab.is_open(), [&] {
    change_and_save();
    lab.screen()->config_edit.set_text("Mine");
    EXPECT(lab.screen()->config_edit.finish(false));
    auto with_mine = stock_only;
    with_mine.emplace_back("Mine", true);
    EXPECT(variants() == with_mine);
    lab.press_accept();
  });
  game.then("out of the lab", lab_can_be_used, [&] {
    const znet::DedicatedLoadout& chosen = server.mech_choices.back();
    EXPECT(chosen.roster == kNewPilotsMech && mech3::find_stock_variant(chosen) < 0);
    EXPECT(mech3::find_rule_fault(chosen, *server.rules_for_mechs).empty());
  });
  // The lobby is first drawn before it has heard that the lab is closed.
  game.then("a frame later", lab_can_be_used, [&] { lab.open(); });
  // Without a loaded map the lab must still know what the weapons weigh.
  game.then("lab for a heavy one", lab.is_open(), [&] {
    mech3::Config* config = mech3::current_pilot()->multiplayer()->slot.config;
    const auto weight_with_weapons = static_cast<float>(config->weight(-1));
    EXPECT(mech3::weapon_weight(0, mech3::kInnerSphere) > 0.0f);
    const float room = mech3::max_mass(kNewPilotsMech) - weight_with_weapons;
    config->armor_tons += room + 1.0f;
    config->modified = 1;
    lab.press_accept();
    EXPECT(std::string(lab.screen()->message.text) == "Not allowed: it is too heavy.");
  });
  game.run();
  EXPECT(game.boxes.empty());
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
    const std::string start = first_map_name() + " could not be loaded: its " + what;
    return [&game, start] {
      const std::string line = game.lobby_line();
      return line.find(start) == 0;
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

// The map's files load, but its gameplay views do not fit in video memory. The
// client answers "load failed", says why in the lobby and can play the next round.
TEST(dedicated_round_game_not_enough_video_memory_then_a_good_load) {
  if (!have_game()) return;
  // An unattended client must not quit the game over it either.
  for (const bool is_attended : {true, false}) {
    RefusingRenderer renderer;
    renderer.refusals_left = 1;
    RoundProgram game("dedicated_video_memory", &renderer);
    FakeRoundServer& server = game.server;
    if (!is_attended) {
      game.engine->may_ask = false;
      game.engine->on_message_box = nullptr;
    }
    game.then_join_from_the_main_menu();
    game.then("lobby", game.lobby_says(kIdleLine), [&] { server.begin(1); });
    const std::string refusal =
        first_map_name() + " could not be loaded: there is not enough video memory.";
    game.then("refused", game.lobby_says(refusal), [&] {
      EXPECT(server.answers.size() == 1);
      EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoadFailed);
      EXPECT(!game.engine->mission_renderer_refused() && mech3::missions().done == 0);
      EXPECT(game.engine->loads == 1 && game.engine->cleanups == 1);
      server.end(DedicatedRoundEnd::kPilotLoadFailed);
      server.begin(2);
    });
    game.then("loaded", game.briefing_says(kWaitingLine), [&] {
      game.expect_held(2);
      server.end(DedicatedRoundEnd::kOperator);
    });
    game.then("back", game.lobby_says("Round ended by the server."), [] {});
    game.run();
    EXPECT(game.boxes.empty());
  }
}

// The gameplay views are lost while the client waits in its briefing, which can
// then draw nothing. It goes back to the lobby instead of showing a frozen screen.
TEST(dedicated_round_game_lost_views_return_to_the_lobby) {
  if (!have_game()) return;
  RefusingRenderer renderer;
  RoundProgram game("dedicated_lost_views", &renderer);
  FakeRoundServer& server = game.server;
  game.then_join_from_the_main_menu();
  game.then("lobby", game.lobby_says(kIdleLine), [&] { server.begin(1); });
  game.then("loaded", game.briefing_says(kWaitingLine), [&] {
    game.expect_held(1);
    server.status.phase = DedicatedRoundPhase::kActive;
    renderer.has_lost_views = true;
  });
  game.then("views lost", game.lobby_says("This game ran out of video memory."), [&] {
    EXPECT(server.answers.size() == 1 && znet::is_dedicated_session());
    EXPECT(!renderer.has_lost_views && !game.engine->mission_targets_unusable());
    EXPECT(game.engine->loads == 1 && game.engine->cleanups == 1);
    server.end(DedicatedRoundEnd::kOperator);
    server.begin(2);
  });
  game.then("loaded again", game.briefing_says(kWaitingLine), [&] { game.expect_held(2); });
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
