#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "gamez/znetwork/dedicated_lobby.h"

// Ours: what a pilot reads about the start of a dedicated server's round. The
// server decides all of it. The lobby (mp_lobby.cpp), the waiting screen
// (briefing.cpp) and the loading window (sdl_loading.cpp) only show it.
namespace mech3 {

struct DedicatedStartLine {
  std::string text;           // empty: nothing to show
  bool is_warning = false;    // the last seconds, shown larger
  uint32_t seconds_left = 0;  // while the timer runs, rounded up
};
DedicatedStartLine dedicated_start_line(const znet::DedicatedLobbyState& state);

bool is_dedicated_pilot_ready(const znet::DedicatedLobbyState& state, uint32_t pilot_id);
bool is_dedicated_pilot_in_mech_lab(const znet::DedicatedLobbyState& state, uint32_t pilot_id);
// READY means something: the server starts rounds by a timer, and none is running.
bool can_dedicated_pilot_be_ready(const znet::DedicatedLobbyState& state, uint32_t pilot_id);

// For example "3 of 4 players loaded.", without those that the round does not
// wait for. Empty if there is nobody else to wait for.
std::string dedicated_load_line(const std::vector<znet::DedicatedPilotLoad>& loads);

// The READY box follows the server. A press takes a moment to come back from
// there, and until then the box shows what the pilot wants. For a fixed time, and
// not just until both agree: the answer to an earlier press may still be on its way.
class DedicatedReadyBox {
 public:
  void press(bool is_wanted);
  void reset() { seconds_left_ = 0.0f; }
  bool is_checked(bool is_ready_on_server, float seconds_passed);

 private:
  bool is_wanted_ = false;
  float seconds_left_ = 0.0f;  // until the box follows the server again
};

}  // namespace mech3
