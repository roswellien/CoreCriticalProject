#include "mech3/dedicated_round.h"

#include <chrono>
#include <cstdio>

#include "mech3/mods.h"

namespace mech3 {

namespace {
using znet::DedicatedLoadOutcome;
using znet::DedicatedRoundPhase;

constexpr uint8_t kRoundMatchProtocol = 3;
// The one map a dedicated round can load so far (c1mp1).
constexpr uint32_t kRoundMapKey = 0x100;

enum class Step : uint8_t {
  kIdle,     // in the lobby, or in no dedicated session
  kLoading,  // the load began and has not been answered
  kWaiting,  // answered; the briefing holds until the round ends
  kLeaving,  // on the way back to the lobby
};

struct ClientRound {
  Step step = Step::kIdle;
  uint64_t started_generation = 0;
  uint32_t requested_map_key = 0;
  bool has_loaded = false;
  std::string load_failure;
  std::chrono::steady_clock::time_point load_began;
  // This client's own reason for not taking part. It is more useful than the
  // server's "a pilot could not load the map" that follows for the same round.
  uint64_t own_reason_generation = 0;
  std::string own_reason;
  bool session_has_rounds = false;
};
ClientRound g_round;

const char* outcome_name(DedicatedLoadOutcome outcome) {
  switch (outcome) {
    case DedicatedLoadOutcome::kLoaded: return "loaded";
    case DedicatedLoadOutcome::kLoadFailed: return "load failed";
    case DedicatedLoadOutcome::kWrongMap: return "wrong map";
    case DedicatedLoadOutcome::kModsActive: return "mods active";
    case DedicatedLoadOutcome::kNone: break;
  }
  return "none";
}

std::string load_failure_line(const std::string& reason) {
  return "This map could not be loaded: " + reason + ".";
}

void keep_own_reason(uint64_t generation, std::string line) {
  g_round.own_reason_generation = generation;
  g_round.own_reason = std::move(line);
}

void answer_load(uint64_t generation, DedicatedLoadOutcome outcome) {
  const bool was_sent = znet::send_dedicated_load_result(generation, outcome);
  std::printf("mw3: dedicated round %llu: answered %s%s\n",
              static_cast<unsigned long long>(generation), outcome_name(outcome),
              was_sent ? "" : " (not sent)");
  std::fflush(stdout);
}

bool is_connection_lost() { return !znet::session().open || znet::session().session_lost; }

// Losing the server clears the agreed protocol at once, so the last answer is
// kept until the lobby has closed the session.
void remember_session_has_rounds() {
  if (!znet::session().open || !znet::is_dedicated_session()) {
    g_round.session_has_rounds = false;
  } else if (!znet::session().session_lost) {
    g_round.session_has_rounds =
        znet::dedicated_match_availability().supported_protocol == kRoundMatchProtocol;
  }
}
}  // namespace

LobbyRoundAction choose_lobby_round_action(const znet::DedicatedRoundStatus& status,
                                           uint64_t started_generation, bool has_gameplay_mods) {
  const bool owes_answer = status.phase != DedicatedRoundPhase::kNone &&
                           status.result == DedicatedLoadOutcome::kNone;
  if (!owes_answer) return LobbyRoundAction::kNone;
  if (status.phase == DedicatedRoundPhase::kEnded) return LobbyRoundAction::kAnswerAlreadyEnded;
  if (status.load.generation == started_generation) return LobbyRoundAction::kAnswerAlreadyStarted;
  if (has_gameplay_mods) return LobbyRoundAction::kAnswerModsActive;
  if (status.load.map_key != kRoundMapKey) return LobbyRoundAction::kAnswerWrongMap;
  return LobbyRoundAction::kStartLoading;
}

DedicatedLoadOutcome judge_round_load(const RoundLoadCheck& check, uint32_t requested_map_key) {
  if (!check.is_loaded || check.has_failed) return DedicatedLoadOutcome::kLoadFailed;
  const StockMpMap* requested = find_stock_mp_map(static_cast<int32_t>(requested_map_key));
  const bool is_requested_map = requested && check.folder_index == requested->folder_index &&
                                check.map_number == requested->map_number;
  return is_requested_map ? DedicatedLoadOutcome::kLoaded : DedicatedLoadOutcome::kWrongMap;
}

const char* round_end_text(znet::DedicatedRoundEnd reason) {
  switch (reason) {
    case znet::DedicatedRoundEnd::kOperator: return "Round ended by the server.";
    case znet::DedicatedRoundEnd::kPilotLeft: return "Round ended. The other pilot left.";
    case znet::DedicatedRoundEnd::kPilotLoadFailed:
      return "Round ended. A pilot could not load the map.";
    case znet::DedicatedRoundEnd::kServerWorldFailed:
      return "Round ended. The server's world failed.";
    case znet::DedicatedRoundEnd::kDeadline: return "Round ended. Loading took too long.";
    case znet::DedicatedRoundEnd::kServerStopping: return "The server is stopping.";
    case znet::DedicatedRoundEnd::kNone: break;
  }
  return "Round ended.";
}

void dedicated_round_forget() { g_round = ClientRound{}; }

const StockMpMap* dedicated_round_poll_lobby() {
  // Back in the lobby: whatever the last round was doing here is over.
  g_round.step = Step::kIdle;
  remember_session_has_rounds();
  if (is_connection_lost()) return nullptr;

  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  const uint64_t generation = status.load.generation;
  const bool has_gameplay_mods = mods_identity().mp_hash != 0;
  switch (choose_lobby_round_action(status, g_round.started_generation, has_gameplay_mods)) {
    case LobbyRoundAction::kNone:
      return nullptr;
    case LobbyRoundAction::kAnswerAlreadyEnded:
      answer_load(generation, DedicatedLoadOutcome::kLoadFailed);
      return nullptr;
    case LobbyRoundAction::kAnswerAlreadyStarted:
      keep_own_reason(generation, load_failure_line("the load did not finish"));
      answer_load(generation, DedicatedLoadOutcome::kLoadFailed);
      return nullptr;
    case LobbyRoundAction::kAnswerModsActive:
      keep_own_reason(generation, "Turn off gameplay mods to play on this server.");
      answer_load(generation, DedicatedLoadOutcome::kModsActive);
      return nullptr;
    case LobbyRoundAction::kAnswerWrongMap:
      keep_own_reason(generation, load_failure_line("this game cannot play it on a server yet"));
      answer_load(generation, DedicatedLoadOutcome::kWrongMap);
      return nullptr;
    case LobbyRoundAction::kStartLoading:
      break;
  }

  g_round.step = Step::kLoading;
  g_round.started_generation = generation;
  g_round.requested_map_key = status.load.map_key;
  g_round.has_loaded = false;
  g_round.load_failure.clear();
  g_round.load_began = std::chrono::steady_clock::now();
  std::printf("mw3: dedicated round %llu: loading map 0x%x\n",
              static_cast<unsigned long long>(generation), status.load.map_key);
  std::fflush(stdout);
  return find_stock_mp_map(static_cast<int32_t>(status.load.map_key));
}

std::string dedicated_round_lobby_line() {
  if (!znet::is_dedicated_session()) return {};
  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  const bool has_own_reason = !g_round.own_reason.empty() &&
                              status.load.generation == g_round.own_reason_generation;
  switch (status.phase) {
    case DedicatedRoundPhase::kNone: {
      const uint8_t protocol = znet::dedicated_match_availability().supported_protocol;
      return protocol == kRoundMatchProtocol ? "Waiting for the server to start a round." : "";
    }
    case DedicatedRoundPhase::kLoading:
    case DedicatedRoundPhase::kActive:
      return has_own_reason ? g_round.own_reason : "The server is starting a round.";
    case DedicatedRoundPhase::kEnded:
      return has_own_reason ? g_round.own_reason : round_end_text(status.end_reason);
  }
  return {};
}

bool dedicated_round_is_held() { return g_round.step != Step::kIdle; }

void dedicated_round_note_load_failure(const std::string& reason) {
  g_round.load_failure = reason;
}

void dedicated_round_finish_load(const RoundLoadCheck& check) {
  if (g_round.step != Step::kLoading) return;
  const DedicatedLoadOutcome outcome = judge_round_load(check, g_round.requested_map_key);
  g_round.has_loaded = outcome == DedicatedLoadOutcome::kLoaded;
  g_round.step = Step::kWaiting;
  if (!g_round.has_loaded) {
    const bool is_wrong_map = outcome == DedicatedLoadOutcome::kWrongMap;
    std::string reason = is_wrong_map ? "a different map was loaded" : g_round.load_failure;
    if (reason.empty()) reason = "its files are incomplete";
    keep_own_reason(g_round.started_generation, load_failure_line(reason));
  }
  const std::chrono::duration<double> load_time =
      std::chrono::steady_clock::now() - g_round.load_began;
  std::printf("mw3: dedicated round %llu: load returned after %.1f s\n",
              static_cast<unsigned long long>(g_round.started_generation), load_time.count());
  answer_load(g_round.started_generation, outcome);
}

void dedicated_round_give_up(const std::string& reason) {
  if (g_round.step != Step::kWaiting || !g_round.has_loaded) return;
  g_round.has_loaded = false;
  keep_own_reason(g_round.started_generation, reason);
}

bool dedicated_round_take_return() {
  remember_session_has_rounds();
  if (g_round.step != Step::kWaiting) return false;
  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  const bool is_current_round = status.load.generation == g_round.started_generation;
  const bool is_round_open = status.phase == DedicatedRoundPhase::kLoading ||
                             status.phase == DedicatedRoundPhase::kActive;
  if (g_round.has_loaded && is_current_round && is_round_open && !is_connection_lost()) {
    return false;
  }
  g_round.step = Step::kLeaving;
  std::printf("mw3: dedicated round %llu: returning to the lobby\n",
              static_cast<unsigned long long>(g_round.started_generation));
  std::fflush(stdout);
  return true;
}

const char* dedicated_round_waiting_text() {
  const bool is_active = znet::dedicated_round_status().phase == DedicatedRoundPhase::kActive;
  return is_active ? "Round active." : "Loaded. Waiting for the other pilot.";
}

bool dedicated_round_runs_unfocused() {
  remember_session_has_rounds();
  return g_round.session_has_rounds;
}

}  // namespace mech3
