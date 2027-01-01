// The game client's part in a dedicated round (mech3/dedicated_round.h),
// without game files: what it answers, when it holds and when it returns.
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "fake_round_server.h"
#include "gamez/znetwork/znet_session.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/dedicated_map_text.h"
#include "mech3/dedicated_return_file.h"
#include "mech3/dedicated_round.h"
#include "mech3/mods.h"
#include "program_harness.h"

namespace {
using mech3::LobbyRoundAction;
using mech3::RoundLoadCheck;
using znet::DedicatedLoadOutcome;
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;

// A joined dedicated session; everything global is put back at the end.
struct RoundSession {
  SavedMounts mounts_before;
  FakeRoundServer server;
  uint64_t mods_before = mech3::mods_identity().mp_hash;
  RoundSession() {
    zutl::set_write_dir(temp_dir("dedicated_round"));  // for the return key's file
    mech3::mods_identity().mp_hash = 0;
    mech3::dedicated_round_forget();
    join();
  }
  ~RoundSession() {
    znet::shutdown();
    znet::session() = znet::Session{};
    mech3::dedicated_round_forget();
    mech3::mods_identity().mp_hash = mods_before;
  }
  void join() {
    znet::session() = znet::Session{};
    znet::initialise(&server);
    EXPECT(znet::join_session("test", "Beta") && znet::is_dedicated_session());
  }
  void load_and_finish(uint64_t generation) {
    server.begin(generation);
    EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
    mech3::dedicated_round_finish_load({true, false, 0, 1});
  }
};
}  // namespace

TEST(dedicated_round_lobby_action_table) {
  znet::DedicatedRoundStatus status;
  EXPECT(mech3::choose_lobby_round_action(status, 0, false) == LobbyRoundAction::kNone);
  status.phase = DedicatedRoundPhase::kLoading;
  status.load.generation = 4;
  status.load.map_key = kC1mp1;
  EXPECT(mech3::choose_lobby_round_action(status, 0, false) == LobbyRoundAction::kStartLoading);
  EXPECT(mech3::choose_lobby_round_action(status, 3, false) == LobbyRoundAction::kStartLoading);
  EXPECT(mech3::choose_lobby_round_action(status, 4, false) ==
         LobbyRoundAction::kAnswerAlreadyStarted);
  EXPECT(mech3::choose_lobby_round_action(status, 0, true) == LobbyRoundAction::kAnswerModsActive);
  status.load.map_key = kNoSuchMap;
  EXPECT(mech3::choose_lobby_round_action(status, 0, false) == LobbyRoundAction::kAnswerWrongMap);
  status.phase = DedicatedRoundPhase::kEnded;
  EXPECT(mech3::choose_lobby_round_action(status, 0, false) ==
         LobbyRoundAction::kAnswerAlreadyEnded);
  status.result = DedicatedLoadOutcome::kLoadFailed;
  EXPECT(mech3::choose_lobby_round_action(status, 0, false) == LobbyRoundAction::kNone);
}

TEST(dedicated_round_only_the_requested_loaded_map_counts) {
  using mech3::judge_round_load;
  EXPECT(judge_round_load({true, false, 0, 1}, kC1mp1) == DedicatedLoadOutcome::kLoaded);
  EXPECT(judge_round_load({false, false, 0, 1}, kC1mp1) == DedicatedLoadOutcome::kLoadFailed);
  EXPECT(judge_round_load({true, true, 0, 1}, kC1mp1) == DedicatedLoadOutcome::kLoadFailed);
  EXPECT(judge_round_load({true, false, 1, 1}, kC1mp1) == DedicatedLoadOutcome::kWrongMap);
  EXPECT(judge_round_load({true, false, 0, 2}, kC1mp1) == DedicatedLoadOutcome::kWrongMap);
  EXPECT(judge_round_load({true, false, 0, 1}, 0x999) == DedicatedLoadOutcome::kWrongMap);
}

TEST(dedicated_round_load_hold_and_return_once) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr && !mech3::dedicated_round_is_held());
  EXPECT(mech3::dedicated_round_lobby_line() == "Waiting for the server to start a round.");

  for (uint64_t generation = 1; generation <= 2; ++generation) {
    server.begin(generation);
    const mech3::StockMpMap* map = mech3::dedicated_round_poll_lobby();
    EXPECT(map && std::strcmp(map->id, "c1mp1") == 0);
    // The briefing draws once before the load: nothing is answered or left yet.
    EXPECT(mech3::dedicated_round_is_held() && !mech3::dedicated_round_take_return());
    EXPECT(server.answers.size() == generation - 1);
    mech3::dedicated_round_finish_load({true, false, 0, 1});
    mech3::dedicated_round_finish_load({true, false, 0, 1});
    EXPECT(server.answers.size() == generation);
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoaded);
    EXPECT(!mech3::dedicated_round_take_return());
    EXPECT(std::string(mech3::dedicated_round_waiting_text()) ==
           "Loaded. Waiting for the server.");
    server.status.phase = DedicatedRoundPhase::kActive;
    EXPECT(!mech3::dedicated_round_take_return());
    EXPECT(std::string(mech3::dedicated_round_waiting_text()) == "Round active.");
    server.end(DedicatedRoundEnd::kOperator);
    EXPECT(mech3::dedicated_round_take_return() && !mech3::dedicated_round_take_return());
    EXPECT(mech3::dedicated_round_poll_lobby() == nullptr && !mech3::dedicated_round_is_held());
    EXPECT(mech3::dedicated_round_lobby_line() == "Round ended by the server.");
  }
}

TEST(dedicated_round_every_load_is_answered_once) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  const auto refused = [&](DedicatedLoadOutcome outcome) {
    const size_t before = server.answers.size();
    EXPECT(mech3::dedicated_round_poll_lobby() == nullptr);
    EXPECT(mech3::dedicated_round_poll_lobby() == nullptr && !mech3::dedicated_round_is_held());
    EXPECT(server.answers.size() == before + 1 && server.answers.back() == outcome);
  };
  // Ended before this client could start: the server's reason is shown.
  server.begin(1);
  server.end(DedicatedRoundEnd::kPilotLeft);
  refused(DedicatedLoadOutcome::kLoadFailed);
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended. Nobody was left in it.");

  // This client's own reason outlives the server's general one, for its round only.
  mech3::mods_identity().mp_hash = 5;
  server.begin(2);
  refused(DedicatedLoadOutcome::kModsActive);
  server.end(DedicatedRoundEnd::kPilotLoadFailed);
  EXPECT(mech3::dedicated_round_lobby_line() == "Turn off gameplay mods to play on this server.");
  mech3::mods_identity().mp_hash = 0;
  server.begin(3, kNoSuchMap);
  refused(DedicatedLoadOutcome::kWrongMap);
  EXPECT(mech3::dedicated_round_lobby_line().find("This map could not be loaded: ") == 0);
  server.begin(4);
  server.end(DedicatedRoundEnd::kPilotLoadFailed);
  refused(DedicatedLoadOutcome::kLoadFailed);
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended. A pilot could not load the map.");

  // Back in the lobby without having answered: not loaded a second time.
  server.begin(5);
  EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
  refused(DedicatedLoadOutcome::kLoadFailed);
}

TEST(dedicated_round_failed_load_returns_with_its_reason) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  server.begin(1);
  EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
  mech3::dedicated_round_note_load_failure("no such world");
  mech3::dedicated_round_finish_load({false, true, 0, 1});
  EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoadFailed);
  EXPECT(mech3::dedicated_round_take_return() && !mech3::dedicated_round_take_return());
  server.end(DedicatedRoundEnd::kPilotLoadFailed);
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr);
  const std::string map_name = mech3::dedicated_map_name(mech3::kDedicatedMaps[0]);
  EXPECT(mech3::dedicated_round_lobby_line() ==
         map_name + " could not be loaded: no such world.");
  // The next load starts clean.
  session.load_and_finish(2);
  EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoaded);
  EXPECT(!mech3::dedicated_round_take_return());
}

TEST(dedicated_round_tells_a_failed_load_of_the_server_from_a_later_failure) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  session.load_and_finish(1);
  server.end(DedicatedRoundEnd::kServerWorldFailed);
  EXPECT(mech3::dedicated_round_lobby_line() ==
         "The server could not load " + mech3::dedicated_map_name(mech3::kDedicatedMaps[0]) + ".");
  session.load_and_finish(2);
  server.status.phase = DedicatedRoundPhase::kActive;
  server.end(DedicatedRoundEnd::kServerWorldFailed);
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended. The server's world failed.");
  // This client joined a running round and was still loading.
  session.load_and_finish(3);
  server.status.has_begun = true;
  server.end(DedicatedRoundEnd::kServerWorldFailed);
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended. The server's world failed.");
}

TEST(dedicated_round_returns_when_its_round_is_gone) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  // Ended while loading: still answered, then left.
  server.begin(1);
  EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
  server.end(DedicatedRoundEnd::kDeadline);
  EXPECT(!mech3::dedicated_round_take_return());
  mech3::dedicated_round_finish_load({true, false, 0, 1});
  EXPECT(server.answers.size() == 1 && mech3::dedicated_round_take_return());
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended. Loading took too long.");
  // Already replaced by the next round: back to the lobby, which starts that one.
  session.load_and_finish(2);
  server.begin(3);
  EXPECT(mech3::dedicated_round_take_return());
  EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
}

TEST(dedicated_round_restarted_server_counts_from_one_again) {
  RoundSession session;
  session.load_and_finish(1);
  session.server.can_return = false;
  session.server.lose_server();
  EXPECT(mech3::dedicated_round_take_return());
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr);
  mech3::dedicated_round_forget();  // the lobby, once it has shown the loss
  session.server.availability = {true, znet::kDedicatedRoundProtocol,
                                 znet::MatchAvailabilityReason::kUnknown};
  session.join();
  session.load_and_finish(1);
  EXPECT(session.server.answers.size() == 2);
  EXPECT(session.server.answers.back() == DedicatedLoadOutcome::kLoaded);
}

TEST(dedicated_round_lost_connection_keeps_the_arena) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  session.load_and_finish(1);
  const znet::DedicatedReturnKey key = server.status.load.return_key;
  server.status.phase = DedicatedRoundPhase::kActive;
  EXPECT(!mech3::dedicated_round_take_return());

  for (int losses = 1; losses <= 2; ++losses) {
    server.lose_server();
    for (int frame = 0; frame < 3; ++frame) EXPECT(!mech3::dedicated_round_take_return());
    EXPECT(server.ticket.address == "test" && server.ticket.key == key);
    EXPECT(server.ticket.pilot_name == "Beta");
    EXPECT(std::string(mech3::dedicated_round_waiting_text()) ==
           "Connection lost. Reconnecting...");
    EXPECT(mech3::dedicated_round_is_held() && mech3::dedicated_round_runs_unfocused());

    // Back: the map is still loaded, so the load is answered at once.
    server.take_back(1);
    EXPECT(!mech3::dedicated_round_take_return() && !mech3::dedicated_round_take_return());
    EXPECT(!znet::session().session_lost && znet::is_dedicated_session());
    EXPECT(server.answers.size() == static_cast<size_t>(1 + losses));
    EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoaded);
    server.status.phase = DedicatedRoundPhase::kActive;
    EXPECT(std::string(mech3::dedicated_round_waiting_text()) == "Round active.");
  }
  server.end(DedicatedRoundEnd::kOperator);
  EXPECT(mech3::dedicated_round_take_return());
}

TEST(dedicated_round_lost_before_the_session_is_told) {
  // The network forgets the round first. The game must not take that for its end.
  RoundSession session;
  session.load_and_finish(1);
  session.server.lose_server();
  znet::session().session_lost = false;
  EXPECT(!mech3::dedicated_round_take_return());
  EXPECT(session.server.way_back == znet::DedicatedReturnState::kTrying);
}

TEST(dedicated_round_lost_again_before_the_next_look) {
  // The network got the client back and lost it again between two frames.
  RoundSession session;
  FakeRoundServer& server = session.server;
  session.load_and_finish(1);
  server.lose_server();
  EXPECT(!mech3::dedicated_round_take_return());
  server.way_back = znet::DedicatedReturnState::kNone;
  EXPECT(!mech3::dedicated_round_take_return() && !mech3::dedicated_round_take_return());
  EXPECT(server.way_back == znet::DedicatedReturnState::kTrying);
}

TEST(dedicated_round_taken_over_leaves_and_says_why) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  session.load_and_finish(1);
  server.can_return = false;
  server.refusal = znet::RefusalReason::kPlaceTakenOver;
  server.lose_server();
  EXPECT(mech3::dedicated_round_take_return());
  EXPECT(std::string(mech3::dedicated_round_lost_text()) ==
         "Another copy of the game took over your place in the round.");
  // The key is the other copy's now.
  mech3::dedicated_round_forget();
  EXPECT(mech3::load_dedicated_return_key("test") != znet::DedicatedReturnKey{});
}

TEST(dedicated_round_lost_during_the_load) {
  // The answer cannot be sent now, so it is given once the client is back.
  RoundSession loading;
  loading.server.begin(1);
  EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
  loading.server.lose_server();
  mech3::dedicated_round_finish_load({true, false, 0, 1});
  EXPECT(loading.server.answers.empty() && !mech3::dedicated_round_take_return());
  loading.server.take_back(1);
  EXPECT(!mech3::dedicated_round_take_return() && loading.server.answers.size() == 1);
}

TEST(dedicated_round_over_when_the_connection_is_back) {
  RoundSession session;
  FakeRoundServer& server = session.server;
  session.load_and_finish(1);
  server.lose_server();
  EXPECT(!mech3::dedicated_round_take_return());
  server.take_as_newcomer(3);
  EXPECT(mech3::dedicated_round_take_return() && !znet::session().session_lost);
  EXPECT(znet::local_id() == 3);
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr);
  EXPECT(mech3::dedicated_round_lobby_line() ==
         "That round is over. Waiting for the next one.");
  // A restarted server's first round is not the one this client has left.
  session.load_and_finish(1);
  EXPECT(server.answers.size() == 2 && !mech3::dedicated_round_take_return());
  server.end(DedicatedRoundEnd::kOperator);
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended by the server.");
}

TEST(dedicated_round_refused_way_back_says_why) {
  std::vector<std::string> texts = {mech3::dedicated_round_lost_text()};
  for (const znet::RefusalReason reason :
       {znet::RefusalReason::kFull, znet::RefusalReason::kDuplicateName,
        znet::RefusalReason::kLocked}) {
    RoundSession session;
    session.load_and_finish(1);
    session.server.lose_server();
    EXPECT(!mech3::dedicated_round_take_return());
    session.server.way_back = znet::DedicatedReturnState::kRefused;
    session.server.refusal = reason;
    EXPECT(mech3::dedicated_round_take_return() && znet::session().session_lost);
    texts.push_back(mech3::dedicated_round_lost_text());
    for (size_t i = 0; i + 1 < texts.size(); ++i) EXPECT(texts[i] != texts.back());
  }
}

TEST(dedicated_round_key_file_outlives_the_game_but_not_the_round) {
  const auto stored = [] { return mech3::load_dedicated_return_key("test"); };
  const znet::DedicatedReturnKey none = {};
  RoundSession session;
  FakeRoundServer& server = session.server;
  session.load_and_finish(1);
  const znet::DedicatedReturnKey key = server.status.load.return_key;
  EXPECT(key != none && stored() == key);
  EXPECT(mech3::load_dedicated_return_key("other server") == none);
  mech3::delete_dedicated_return_key("other server", key);
  EXPECT(stored() == key);

  // A second game in the same folder has saved its own key. It keeps that one
  // when the first game's player leaves.
  const znet::DedicatedReturnKey second_key = {0x22};
  mech3::save_dedicated_return_key("test", second_key);
  mech3::dedicated_round_leave();
  EXPECT(stored() == second_key);
  session.load_and_finish(1);

  // Lost, or stopped without a word: still there.
  server.lose_server();
  mech3::dedicated_round_forget();
  EXPECT(stored() == key);

  // Over, seen from the arena or from the lobby.
  session.join();
  server.availability = {true, znet::kDedicatedRoundProtocol,
                         znet::MatchAvailabilityReason::kUnknown};
  session.load_and_finish(2);
  EXPECT(stored() == server.status.load.return_key);
  server.end(DedicatedRoundEnd::kOperator);
  EXPECT(mech3::dedicated_round_take_return() && stored() == none);
  session.load_and_finish(3);
  EXPECT(stored() != none);
  server.end(DedicatedRoundEnd::kOperator);
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr && stored() == none);

  // The player leaves.
  session.load_and_finish(4);
  mech3::dedicated_round_leave();
  EXPECT(stored() == none);

  // Half a file, or something else, is no key.
  mech3::save_dedicated_return_key("test", key);
  const std::string path = zutl::write_path("dedicated-return-key.txt");
  std::ofstream(path, std::ios::trunc) << "test\nab12";
  EXPECT(stored() == none);
  std::ofstream(path, std::ios::trunc) << "test\n" << std::string(32, 'x') << '\n';
  EXPECT(stored() == none);
}

TEST(dedicated_round_end_texts_differ) {
  std::vector<std::string> texts;
  for (int reason = 1; reason <= 6; ++reason) {
    texts.push_back(mech3::round_end_text(static_cast<DedicatedRoundEnd>(reason)));
    for (size_t i = 0; i + 1 < texts.size(); ++i) EXPECT(texts[i] != texts.back());
  }
}

TEST(dedicated_round_runs_unfocused_only_with_rounds) {
  znet::session() = znet::Session{};
  mech3::dedicated_round_forget();
  EXPECT(!mech3::dedicated_round_runs_unfocused());
  RoundSession session;
  FakeRoundServer& server = session.server;
  // A lobby-only server, and its loss: as before rounds existed.
  server.availability = {true, 1, znet::MatchAvailabilityReason::kUnknown};
  EXPECT(!mech3::dedicated_round_runs_unfocused());
  server.lose_server();
  EXPECT(!mech3::dedicated_round_runs_unfocused());

  // The lobby alone must notice the agreement: nothing asks about focus while
  // the window has it.
  server.availability = {true, znet::kDedicatedRoundProtocol,
                         znet::MatchAvailabilityReason::kUnknown};
  session.join();
  mech3::dedicated_round_poll_lobby();
  server.lose_server();
  EXPECT(mech3::dedicated_round_runs_unfocused());
  znet::close_session();
  EXPECT(!mech3::dedicated_round_runs_unfocused());

  // A player-hosted lobby has no server rounds.
  znet::Hub hub;
  znet::session() = znet::Session{};
  znet::initialise(hub.endpoint());
  EXPECT(znet::host_session(znet::SessionDesc{}, "Ann"));
  EXPECT(!mech3::dedicated_round_runs_unfocused());
  znet::shutdown();  // the hub goes before the session
}
