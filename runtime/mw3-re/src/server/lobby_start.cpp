#include "server/lobby_start.h"

#include <algorithm>

namespace mw3server {

void LobbyStart::update(size_t player_count, bool is_everyone_ready, TimePoint now) {
  if (player_count < settings_.min_players) {
    stop();
    return;
  }
  if (!deadline_) deadline_ = now + settings_.timer;
  if (!is_everyone_ready) {
    ready_deadline_.reset();
  } else if (!ready_deadline_) {
    ready_deadline_ = now + settings_.ready_timer;
  }
}

void LobbyStart::stop() {
  deadline_.reset();
  ready_deadline_.reset();
}

std::chrono::milliseconds LobbyStart::time_left(TimePoint now) const {
  using Milliseconds = std::chrono::milliseconds;
  if (!deadline_) return Milliseconds{0};
  const TimePoint end = ready_deadline_ ? std::min(*deadline_, *ready_deadline_) : *deadline_;
  return std::max(std::chrono::ceil<Milliseconds>(end - now), Milliseconds{0});
}

bool LobbyStart::is_due(TimePoint now) const {
  return is_timer_running() && time_left(now).count() == 0;
}

}  // namespace mw3server
