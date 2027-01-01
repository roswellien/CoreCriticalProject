#include "mech3/dedicated_lobby_view.h"

#include <algorithm>

namespace mech3 {

namespace {
// Longer than a usable connection needs for the way to the server and back.
constexpr float kPressShownSeconds = 1.0f;

const znet::DedicatedLobbyPlayer* find_player(const znet::DedicatedLobbyState& state,
                                              uint32_t pilot_id) {
  const auto found = std::find_if(
      state.players.begin(), state.players.end(),
      [&](const znet::DedicatedLobbyPlayer& player) { return player.pilot_id == pilot_id; });
  return found != state.players.end() ? &*found : nullptr;
}
}  // namespace

DedicatedStartLine dedicated_start_line(const znet::DedicatedLobbyState& state) {
  DedicatedStartLine line;
  if (state.is_timer_running) {
    line.seconds_left = state.ms_left / 1000 + (state.ms_left % 1000 != 0 ? 1 : 0);
    line.is_warning = state.ms_left <= znet::kDedicatedStartWarningMs;
    const std::string seconds = std::to_string(line.seconds_left);
    if (line.seconds_left == 0) {
      line.text = "Starting...";
    } else if (line.is_warning) {
      line.text = "Starts in " + seconds;
    } else {
      line.text = "Round starts in " + seconds + " s";
    }
    return line;
  }
  if (state.players.size() < state.min_players) {
    const size_t missing = state.min_players - state.players.size();
    line.text = "Waiting for " + std::to_string(missing) +
                (missing == 1 ? " more player" : " more players");
  }
  return line;
}

bool is_dedicated_pilot_ready(const znet::DedicatedLobbyState& state, uint32_t pilot_id) {
  const znet::DedicatedLobbyPlayer* player = find_player(state, pilot_id);
  return player != nullptr && player->is_ready();
}

bool is_dedicated_pilot_in_mech_lab(const znet::DedicatedLobbyState& state, uint32_t pilot_id) {
  const znet::DedicatedLobbyPlayer* player = find_player(state, pilot_id);
  return player != nullptr && player->activity == znet::DedicatedLobbyActivity::kInMechLab;
}

bool can_dedicated_pilot_be_ready(const znet::DedicatedLobbyState& state, uint32_t pilot_id) {
  return state.min_players > 0 && find_player(state, pilot_id) != nullptr;
}

std::string dedicated_load_line(const std::vector<znet::DedicatedPilotLoad>& loads) {
  size_t awaited = 0;
  size_t loaded = 0;
  for (const znet::DedicatedPilotLoad& load : loads) {
    if (load.stage != znet::DedicatedLoadStage::kNotAwaited) ++awaited;
    if (load.stage == znet::DedicatedLoadStage::kLoaded) ++loaded;
  }
  if (awaited < 2) return {};
  return std::to_string(loaded) + " of " + std::to_string(awaited) + " players loaded.";
}

void DedicatedReadyBox::press(bool is_wanted) {
  is_wanted_ = is_wanted;
  seconds_left_ = kPressShownSeconds;
}

bool DedicatedReadyBox::is_checked(bool is_ready_on_server, float seconds_passed) {
  seconds_left_ = std::max(0.0f, seconds_left_ - seconds_passed);
  return seconds_left_ > 0.0f ? is_wanted_ : is_ready_on_server;
}

}  // namespace mech3
