#pragma once

#include <chrono>
#include <cstddef>
#include <optional>

namespace mw3server {

struct StartSettings {
  size_t min_players = 2;
  std::chrono::seconds timer{60};
  std::chrono::seconds ready_timer{5};  // what is left at most once everybody is ready
};

// When the lobby's next round starts. Knows only the rules: the caller says what
// time it is and who is in the lobby.
class LobbyStart {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;

  explicit LobbyStart(const StartSettings& settings = {}) : settings_(settings) {}

  // To be called again and again while the lobby could start a round.
  void update(size_t player_count, bool is_everyone_ready, TimePoint now);
  // No round can start at present. The next update() begins with the full time.
  void stop();

  bool is_timer_running() const { return deadline_.has_value(); }
  bool is_shortened() const { return ready_deadline_.has_value(); }
  // Zero when the round is due, and also while no timer runs.
  std::chrono::milliseconds time_left(TimePoint now) const;
  bool is_due(TimePoint now) const;

 private:
  StartSettings settings_;
  // The normal end of the timer. It keeps running behind a shortened one, so that
  // nobody can delay the start by taking READY back.
  std::optional<TimePoint> deadline_;
  std::optional<TimePoint> ready_deadline_;  // only while everybody is ready
};

}  // namespace mw3server
