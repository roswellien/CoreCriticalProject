#pragma once
#include <cstdint>
#include <string>

#include "gamez/znetwork/znet_session.h"
#include "mech3/mp_stock.h"

// Ours: a game client's part in a dedicated server's round. The server asks
// the lobby to load a map; the client answers that load exactly once, waits in
// the briefing (no mech, no peer-to-peer game) and returns to the lobby when
// the round ends. The server cannot start another round until every connected
// client has answered, so a load this client will not start is answered too.
//
// A lost connection does not end the round, on the server or here: a client
// that has loaded stays in the arena while the network gets it back in.
//
// This module only decides and remembers. The lobby (mp_lobby.cpp), the
// briefing (briefing.cpp) and the mission load (app_mission.cpp) act on it.
namespace mech3 {

// ---- the decisions, apart from the game ----

enum class LobbyRoundAction : uint8_t {
  kNone,
  kStartLoading,
  kAnswerAlreadyEnded,
  kAnswerAlreadyStarted,
  kAnswerModsActive,
  kAnswerWrongMap,
};

// What the lobby does about the server's latest round. `started_generation`
// is the last round whose load began here, 0 for none.
LobbyRoundAction choose_lobby_round_action(const znet::DedicatedRoundStatus& status,
                                           uint64_t started_generation, bool has_gameplay_mods);

// The answer once a load has returned.
struct RoundLoadCheck {
  bool is_loaded = false;
  bool has_failed = false;
  int32_t folder_index = -1;
  int32_t map_number = 0;
};
znet::DedicatedLoadOutcome judge_round_load(const RoundLoadCheck& check,
                                            uint32_t requested_map_key);

const char* round_end_text(znet::DedicatedRoundEnd reason);

// ---- this client's round ----

// Everything about this session is forgotten: the player left the server or
// lost it. A restarted server numbers its rounds from 1 again, so keeping the
// last started round would refuse its first ones.
void dedicated_round_forget();
// The same when the player chose to leave: the place in the round is given up.
void dedicated_round_leave();

// Before joining a server: tells it which mech this pilot wants to have. For now that is
// always the Mad Cat, because it is the only one this client can show (dedicated_mechs()).
void dedicated_round_offer_mech();

// Called by the lobby each frame. Answers a load that will not start. Returns
// the map to load when one should: the round then counts as started.
const StockMpMap* dedicated_round_poll_lobby();
// The lobby's line about rounds, empty when this server runs none.
std::string dedicated_round_lobby_line();

// A loaded, held round this client can no longer show: the next
// dedicated_round_take_return() is true and the lobby gives the reason. The
// server has its "loaded" answer already, so it is not told.
void dedicated_round_give_up(const std::string& reason);

// A round's load has begun and this client has not returned to the lobby yet.
bool dedicated_round_is_held();
// Why the mission load failed, shown later in the lobby.
void dedicated_round_note_load_failure(const std::string& reason);
// The mission load has returned: this client's one answer goes to the server.
void dedicated_round_finish_load(const RoundLoadCheck& check);
// Called each frame in the arena, where it also looks after a lost connection.
// True once per round, when a client that has answered should leave the arena.
bool dedicated_round_take_return();
// The connection is lost, and the round goes on without this pilot meanwhile.
bool dedicated_round_is_reconnecting();
// The waiting screen's line.
std::string dedicated_round_waiting_text();
// What the lobby tells the player whose connection was lost for good.
const char* dedicated_round_lost_text();

// The game must keep running in an unfocused window: this session has rounds,
// or had them and was just lost, which the lobby still has to tell the player.
bool dedicated_round_runs_unfocused();

}  // namespace mech3
