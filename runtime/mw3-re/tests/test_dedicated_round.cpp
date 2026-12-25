// The game client's part in a dedicated round (mech3/dedicated_round.h),
// without game files: what it answers, when it holds and when it returns.
#include <cstring>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/znetwork/znet_session.h"
#include "mech3/dedicated_round.h"
#include "mech3/mods.h"

namespace {
using mech3::LobbyRoundAction;
using mech3::RoundLoadCheck;
using znet::DedicatedLoadOutcome;
using znet::DedicatedRoundEnd;
using znet::DedicatedRoundPhase;

constexpr uint32_t kC1mp1 = 0x100;
constexpr uint32_t kC2mp1 = 0x101;

// A server's side of a dedicated session, driven by the test.
struct RoundTransport : znet::Transport {
  znet::DedicatedRoundStatus status;
  znet::MatchAvailability availability{true, 2, znet::MatchAvailabilityReason::kUnknown};
  std::vector<DedicatedLoadOutcome> answers;

  void begin(uint64_t generation, uint32_t map_key = kC1mp1) {
    status = znet::DedicatedRoundStatus{};
    status.phase = DedicatedRoundPhase::kLoading;
    status.load.generation = generation;
    status.load.map_key = map_key;
  }
  void end(DedicatedRoundEnd reason) {
    status.phase = DedicatedRoundPhase::kEnded;
    status.end_reason = reason;
  }
  // As EnetTransport does it: the round and the protocol are gone at once.
  void lose_server() {
    status = znet::DedicatedRoundStatus{};
    availability = znet::MatchAvailability{};
    znet::session().session_lost = true;
  }

  bool host(const znet::SessionDesc&) override { return false; }
  bool join(const std::string&) override { return true; }
  uint32_t create_player(const std::string&, const std::string&) override { return 2; }
  void close() override {}
  bool send(uint32_t, const void*, size_t, bool, uint32_t*) override { return false; }
  bool receive(znet::Packet*) override { return false; }
  znet::SessionMode session_mode() const override { return znet::SessionMode::kDedicatedServer; }
  znet::MatchAvailability match_availability() const override { return availability; }
  znet::DedicatedRoundStatus round_status() const override { return status; }
  bool send_load_result(uint64_t generation, DedicatedLoadOutcome outcome) override {
    if (generation != status.load.generation || status.result != DedicatedLoadOutcome::kNone) {
      return false;
    }
    status.result = outcome;
    answers.push_back(outcome);
    return true;
  }
};

// A joined dedicated session; everything global is put back at the end.
struct RoundSession {
  RoundTransport server;
  uint64_t mods_before = mech3::mods_identity().mp_hash;
  RoundSession() {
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
  status.load.map_key = kC2mp1;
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
  RoundTransport& server = session.server;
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
           "Loaded. Waiting for the other pilot.");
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
  RoundTransport& server = session.server;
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
  EXPECT(mech3::dedicated_round_lobby_line() == "Round ended. The other pilot left.");

  // This client's own reason outlives the server's general one, for its round only.
  mech3::mods_identity().mp_hash = 5;
  server.begin(2);
  refused(DedicatedLoadOutcome::kModsActive);
  server.end(DedicatedRoundEnd::kPilotLoadFailed);
  EXPECT(mech3::dedicated_round_lobby_line() == "Turn off gameplay mods to play on this server.");
  mech3::mods_identity().mp_hash = 0;
  server.begin(3, kC2mp1);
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
  RoundTransport& server = session.server;
  server.begin(1);
  EXPECT(mech3::dedicated_round_poll_lobby() != nullptr);
  mech3::dedicated_round_note_load_failure("no such world");
  mech3::dedicated_round_finish_load({false, true, 0, 1});
  EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoadFailed);
  EXPECT(mech3::dedicated_round_take_return() && !mech3::dedicated_round_take_return());
  server.end(DedicatedRoundEnd::kPilotLoadFailed);
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr);
  EXPECT(mech3::dedicated_round_lobby_line() == "This map could not be loaded: no such world.");
  // The next load starts clean.
  session.load_and_finish(2);
  EXPECT(server.answers.back() == DedicatedLoadOutcome::kLoaded);
  EXPECT(!mech3::dedicated_round_take_return());
}

TEST(dedicated_round_returns_when_its_round_is_gone) {
  RoundSession session;
  RoundTransport& server = session.server;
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
  session.server.lose_server();
  EXPECT(mech3::dedicated_round_take_return());
  EXPECT(mech3::dedicated_round_poll_lobby() == nullptr);
  mech3::dedicated_round_forget();  // the lobby, once it has shown the loss
  session.server.availability = {true, 2, znet::MatchAvailabilityReason::kUnknown};
  session.join();
  session.load_and_finish(1);
  EXPECT(session.server.answers.size() == 2);
  EXPECT(session.server.answers.back() == DedicatedLoadOutcome::kLoaded);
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
  RoundTransport& server = session.server;
  // A lobby-only server, and its loss: as before rounds existed.
  server.availability = {true, 1, znet::MatchAvailabilityReason::kUnknown};
  EXPECT(!mech3::dedicated_round_runs_unfocused());
  server.lose_server();
  EXPECT(!mech3::dedicated_round_runs_unfocused());

  // The lobby alone must notice the agreement: nothing asks about focus while
  // the window has it.
  server.availability = {true, 2, znet::MatchAvailabilityReason::kUnknown};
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
