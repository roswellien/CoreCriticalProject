#include "mech3/dedicated_round.h"

#include <chrono>
#include <cstdio>

#include "gamez/znetwork/znet_dplay.h"
#include "mech3/dedicated_lobby_view.h"
#include "mech3/dedicated_map_text.h"
#include "mech3/dedicated_maps.h"
#include "mech3/dedicated_return_file.h"
#include "mech3/dedicated_score.h"
#include "mech3/mods.h"

namespace mech3 {

namespace {
using znet::DedicatedLoadOutcome;
using znet::DedicatedRoundPhase;

enum class Step : uint8_t {
  kIdle,       // in the lobby, or in no dedicated session
  kLoading,    // the load began and has not been answered
  kWaiting,    // answered; in the briefing or the arena until the round ends
  kReturning,  // the same, but the connection was lost and is being restored
  kLeaving,    // on the way back to the lobby
};

struct ClientRound {
  Step step = Step::kIdle;
  uint64_t started_generation = 0;
  uint32_t requested_map_key = 0;
  std::string map_name;
  bool has_loaded = false;
  std::string load_failure;
  std::chrono::steady_clock::time_point load_began;
  // This client's own reason for not taking part. It is more useful than the
  // server's "a pilot could not load the map" that follows for the same round.
  uint64_t own_reason_generation = 0;
  std::string own_reason;
  bool session_has_rounds = false;
  znet::DedicatedReturnTicket return_ticket;
  // Made once, because the winner's name is not known any more after they have left.
  std::string result_text;
  bool has_missed_end = false;  // the round was over when the connection came back
  znet::RefusalReason return_refusal = znet::RefusalReason::kNone;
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

// Only for use in the lobby, as dedicated_map_name().
std::string map_name_of(uint32_t map_key) {
  const DedicatedMap* const map = find_dedicated_map(map_key);
  return map != nullptr ? dedicated_map_name(*map) : "This map";
}

// The lobby names the next map meanwhile, so this says which one it was.
std::string load_failure_line(const std::string& map_name, const std::string& reason) {
  return map_name + " could not be loaded: " + reason + ".";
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

// The server's answer about rounds is gone while the connection is lost, and
// asked for again afterwards. The last one is kept meanwhile: a game that
// stopped running in the background could not get its connection back.
void remember_session_has_rounds() {
  if (!znet::session().open || !znet::is_dedicated_session()) {
    g_round.session_has_rounds = false;
  } else if (znet::dedicated_match_availability().answered) {
    g_round.session_has_rounds =
        znet::dedicated_match_availability().supported_protocol == znet::kDedicatedRoundProtocol;
  }
}

void remember_return_ticket(const znet::DedicatedRoundLoad& load) {
  znet::DedicatedReturnTicket& ticket = g_round.return_ticket;
  ticket.address = znet::session().joined_address;
  ticket.key = load.return_key;
  const znet::PlayerRecord* pilot = znet::player(znet::local_id());
  ticket.pilot_name = pilot != nullptr ? pilot->short_name : "";
  save_dedicated_return_key(ticket.address, ticket.key);
}

void give_up_return_ticket() {
  delete_dedicated_return_key(g_round.return_ticket.address, g_round.return_ticket.key);
  g_round.return_ticket = znet::DedicatedReturnTicket{};
}

// A round that is over cannot be returned to.
void delete_key_of_ended_round(const znet::DedicatedRoundStatus& status) {
  const bool has_ended = status.phase == DedicatedRoundPhase::kEnded;
  const bool has_key = g_round.return_ticket.key != znet::DedicatedReturnKey{};
  if (has_ended && has_key) give_up_return_ticket();
}

void print_round_line(const char* what) {
  std::printf("mw3: dedicated round %llu: %s\n",
              static_cast<unsigned long long>(g_round.started_generation), what);
  std::fflush(stdout);
}

bool leave_arena() {
  g_round.step = Step::kLeaving;
  print_round_line("returning to the lobby");
  return true;
}

// The connection is being restored. True when the arena must be left after all.
bool continue_returning() {
  switch (znet::continue_dedicated_return()) {
    case znet::DedicatedReturnState::kTrying:
      return false;
    case znet::DedicatedReturnState::kReturned:
      g_round.step = Step::kWaiting;
      print_round_line("back after a lost connection");
      // The map is still loaded, so the server gets its answer at once.
      answer_load(g_round.started_generation, DedicatedLoadOutcome::kLoaded);
      return false;
    case znet::DedicatedReturnState::kNewcomer: {
      print_round_line("over when the connection came back");
      give_up_return_ticket();
      const bool leaves = leave_arena();
      // The server may already have a new round, with the old one's number.
      g_round.started_generation = 0;
      g_round.has_missed_end = true;
      return leaves;
    }
    case znet::DedicatedReturnState::kRefused:
      print_round_line("the server refused the way back");
      g_round.return_refusal = znet::last_refusal();
      return leave_arena();
    case znet::DedicatedReturnState::kNone:
      // Back, and lost again before this look. The next one starts anew.
      g_round.step = Step::kWaiting;
      return false;
  }
  return leave_arena();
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
  if (!find_dedicated_map(status.load.map_key)) return LobbyRoundAction::kAnswerWrongMap;
  return LobbyRoundAction::kStartLoading;
}

DedicatedLoadOutcome judge_round_load(const RoundLoadCheck& check, uint32_t requested_map_key) {
  if (!check.is_loaded || check.has_failed) return DedicatedLoadOutcome::kLoadFailed;
  const DedicatedMap* requested = find_dedicated_map(requested_map_key);
  const bool is_requested_map = requested && check.folder_index == requested->map.folder_index &&
                                check.map_number == requested->map.map_number;
  return is_requested_map ? DedicatedLoadOutcome::kLoaded : DedicatedLoadOutcome::kWrongMap;
}

const char* round_end_text(znet::DedicatedRoundEnd reason) {
  switch (reason) {
    case znet::DedicatedRoundEnd::kOperator: return "Round ended by the server.";
    case znet::DedicatedRoundEnd::kPilotLeft: return "Round ended. Nobody was left in it.";
    case znet::DedicatedRoundEnd::kPilotLoadFailed:
      return "Round ended. A pilot could not load the map.";
    case znet::DedicatedRoundEnd::kServerWorldFailed:
      return "Round ended. The server's world failed.";
    case znet::DedicatedRoundEnd::kDeadline: return "Round ended. Loading took too long.";
    case znet::DedicatedRoundEnd::kServerStopping: return "The server is stopping.";
    case znet::DedicatedRoundEnd::kTimeLimit: return "Round over. The time is up.";
    case znet::DedicatedRoundEnd::kKillLimit: return "Round over. The kill limit was reached.";
    case znet::DedicatedRoundEnd::kNone: break;
  }
  return "Round ended.";
}

void dedicated_round_forget() { g_round = ClientRound{}; }

void dedicated_round_leave() {
  give_up_return_ticket();
  dedicated_round_forget();
}

const StockMpMap* dedicated_round_poll_lobby() {
  // Back in the lobby: whatever the last round was doing here is over.
  g_round.step = Step::kIdle;
  remember_session_has_rounds();
  if (is_connection_lost()) return nullptr;

  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  const uint64_t generation = status.load.generation;
  const bool has_gameplay_mods = mods_identity().mp_hash != 0;
  delete_key_of_ended_round(status);
  switch (choose_lobby_round_action(status, g_round.started_generation, has_gameplay_mods)) {
    case LobbyRoundAction::kNone:
      return nullptr;
    case LobbyRoundAction::kAnswerAlreadyEnded:
      answer_load(generation, DedicatedLoadOutcome::kLoadFailed);
      return nullptr;
    case LobbyRoundAction::kAnswerAlreadyStarted:
      keep_own_reason(generation, load_failure_line(g_round.map_name, "the load did not finish"));
      answer_load(generation, DedicatedLoadOutcome::kLoadFailed);
      return nullptr;
    case LobbyRoundAction::kAnswerModsActive:
      keep_own_reason(generation, "Turn off gameplay mods to play on this server.");
      answer_load(generation, DedicatedLoadOutcome::kModsActive);
      return nullptr;
    case LobbyRoundAction::kAnswerWrongMap:
      keep_own_reason(generation, load_failure_line("This map",
                                                    "this game cannot play it on a server yet"));
      answer_load(generation, DedicatedLoadOutcome::kWrongMap);
      return nullptr;
    case LobbyRoundAction::kStartLoading:
      break;
  }

  g_round.step = Step::kLoading;
  g_round.started_generation = generation;
  g_round.requested_map_key = status.load.map_key;
  g_round.map_name = map_name_of(status.load.map_key);
  g_round.has_loaded = false;
  g_round.load_failure.clear();
  g_round.load_began = std::chrono::steady_clock::now();
  g_round.has_missed_end = false;
  g_round.result_text.clear();
  remember_return_ticket(status.load);
  std::printf("mw3: dedicated round %llu: loading map 0x%x\n",
              static_cast<unsigned long long>(generation), status.load.map_key);
  std::fflush(stdout);
  return &find_dedicated_map(status.load.map_key)->map;
}

bool dedicated_round_needs_lobby() {
  if (is_connection_lost()) return true;
  const bool has_gameplay_mods = mods_identity().mp_hash != 0;
  return choose_lobby_round_action(znet::dedicated_round_status(), g_round.started_generation,
                                   has_gameplay_mods) != LobbyRoundAction::kNone;
}

namespace {
// Only a round that has reached a limit has a winner.
std::string result_of(const znet::DedicatedRoundStatus& status) {
  const bool is_decided = status.end_reason == znet::DedicatedRoundEnd::kTimeLimit ||
                          status.end_reason == znet::DedicatedRoundEnd::kKillLimit;
  if (!is_decided) return "";
  if (g_round.result_text.empty()) {
    g_round.result_text = dedicated_result_text(status.final_scores);
  }
  return " " + g_round.result_text;
}

std::string ended_round_line(const znet::DedicatedRoundStatus& status) {
  const bool has_failed_to_load =
      status.end_reason == znet::DedicatedRoundEnd::kServerWorldFailed && !status.has_begun;
  if (has_failed_to_load) {
    return "The server could not load " + map_name_of(status.load.map_key) + ".";
  }
  return round_end_text(status.end_reason) + result_of(status);
}
}  // namespace

std::string dedicated_round_lobby_line() {
  if (!znet::is_dedicated_session()) return {};
  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  const bool has_own_reason = !g_round.own_reason.empty() &&
                              status.load.generation == g_round.own_reason_generation;
  switch (status.phase) {
    case DedicatedRoundPhase::kNone: {
      if (g_round.has_missed_end) return "That round is over. Waiting for the next one.";
      const uint8_t protocol = znet::dedicated_match_availability().supported_protocol;
      const bool has_rounds = protocol == znet::kDedicatedRoundProtocol;
      if (!has_rounds) return "";
      const bool has_timer = znet::dedicated_lobby_state().min_players > 0;
      return has_timer ? "The round starts sooner if all are READY."
                       : "Waiting for the server to start a round.";
    }
    case DedicatedRoundPhase::kLoading:
    case DedicatedRoundPhase::kActive:
      return has_own_reason ? g_round.own_reason : "The server is starting a round.";
    case DedicatedRoundPhase::kEnded:
      if (has_own_reason) return g_round.own_reason;
      return ended_round_line(status);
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
    keep_own_reason(g_round.started_generation, load_failure_line(g_round.map_name, reason));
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
  if (g_round.step == Step::kReturning) return continue_returning();
  if (g_round.step != Step::kWaiting) return false;
  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  delete_key_of_ended_round(status);
  // The network forgets the round as soon as the connection is gone, a moment
  // before the session is told.
  const bool is_lost = is_connection_lost() || status.phase == DedicatedRoundPhase::kNone;
  if (g_round.has_loaded && is_lost) {
    if (znet::start_dedicated_return(g_round.return_ticket)) {
      g_round.step = Step::kReturning;
      print_round_line("connection lost, staying in the arena");
      return false;
    }
    if (znet::last_refusal() == znet::RefusalReason::kPlaceTakenOver) {
      print_round_line("another game took over this place");
      g_round.return_refusal = znet::RefusalReason::kPlaceTakenOver;
    }
  }
  const bool is_current_round = status.load.generation == g_round.started_generation;
  const bool is_round_open = status.phase == DedicatedRoundPhase::kLoading ||
                             status.phase == DedicatedRoundPhase::kActive;
  if (g_round.has_loaded && is_current_round && is_round_open && !is_connection_lost()) {
    return false;
  }
  return leave_arena();
}

bool dedicated_round_is_reconnecting() { return g_round.step == Step::kReturning; }

std::string dedicated_round_waiting_text() {
  if (g_round.step == Step::kReturning) return "Connection lost. Reconnecting...";
  const znet::DedicatedRoundStatus status = znet::dedicated_round_status();
  if (status.phase == DedicatedRoundPhase::kActive) return "Round active.";
  const std::string load_line = dedicated_load_line(status.pilot_loads);
  return load_line.empty() ? "Loaded. Waiting for the server." : load_line;
}

const char* dedicated_round_lost_text() {
  switch (g_round.return_refusal) {
    case znet::RefusalReason::kNone:
      return "Connection to the dedicated server was lost.";
    case znet::RefusalReason::kFull:
      return "Your place in the round was given to another pilot.";
    case znet::RefusalReason::kDuplicateName:
      return "Another pilot uses your name now. Join again with another name.";
    case znet::RefusalReason::kPlaceTakenOver:
      return "Another copy of the game took over your place in the round.";
    default:
      return "The server did not let you back into the round.";
  }
}

bool dedicated_round_runs_unfocused() {
  remember_session_has_rounds();
  return g_round.session_has_rounds;
}

}  // namespace mech3
