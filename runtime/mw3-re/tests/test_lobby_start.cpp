#include <chrono>

#include "check.h"
#include "server/lobby_start.h"

namespace {

using mw3server::LobbyStart;
using std::chrono::milliseconds;
using std::chrono::seconds;

const LobbyStart::TimePoint kBegin = LobbyStart::TimePoint(std::chrono::hours(1));

}  // namespace

TEST(lobby_start_timer_needs_enough_players) {
  LobbyStart start;
  EXPECT(!start.is_timer_running() && !start.is_due(kBegin));
  start.update(0, true, kBegin);  // nobody is there, so nobody is missing a READY
  start.update(1, true, kBegin);
  EXPECT(!start.is_timer_running());

  start.update(2, false, kBegin);
  EXPECT(start.is_timer_running() && !start.is_shortened());
  EXPECT(start.time_left(kBegin) == seconds(60));
  start.update(2, false, kBegin + seconds(20));
  EXPECT(start.time_left(kBegin + seconds(20)) == seconds(40));

  // One leaves, and the timer begins anew once there are enough again.
  start.update(1, false, kBegin + seconds(21));
  EXPECT(!start.is_timer_running() && start.time_left(kBegin + seconds(21)) == seconds(0));
  EXPECT(!start.is_due(kBegin + seconds(100)));
  start.update(2, false, kBegin + seconds(30));
  EXPECT(start.time_left(kBegin + seconds(30)) == seconds(60));
  EXPECT(!start.is_due(kBegin + seconds(90) - milliseconds(1)));
  EXPECT(start.is_due(kBegin + seconds(90)));
  EXPECT(start.is_due(kBegin + seconds(1000)));
}

TEST(lobby_start_ready_shortens_the_timer_only_while_everybody_is) {
  LobbyStart start;
  start.update(2, false, kBegin);
  start.update(2, true, kBegin + seconds(10));
  EXPECT(start.is_shortened());
  EXPECT(start.time_left(kBegin + seconds(10)) == seconds(5));
  start.update(2, true, kBegin + seconds(12));  // it does not begin again
  EXPECT(start.time_left(kBegin + seconds(12)) == seconds(3));

  // Someone takes READY back, or a new player comes: the time really left.
  start.update(3, false, kBegin + seconds(13));
  EXPECT(!start.is_shortened());
  EXPECT(start.time_left(kBegin + seconds(13)) == seconds(47));

  start.update(3, true, kBegin + seconds(20));
  EXPECT(!start.is_due(kBegin + seconds(25) - milliseconds(1)));
  EXPECT(start.is_due(kBegin + seconds(25)));
}

TEST(lobby_start_ready_never_lengthens_the_timer) {
  LobbyStart start;
  start.update(2, false, kBegin);
  start.update(2, true, kBegin + seconds(57));
  EXPECT(start.time_left(kBegin + seconds(57)) == seconds(3));

  // Pressing READY again and again cannot delay the start either.
  LobbyStart pressed;
  for (int i = 0; i < 60; ++i) {
    const LobbyStart::TimePoint now = kBegin + seconds(i);
    pressed.update(2, i % 2 == 1, now);
    EXPECT(!pressed.is_due(now));
  }
  pressed.update(2, false, kBegin + seconds(60));
  EXPECT(pressed.is_due(kBegin + seconds(60)));
}

TEST(lobby_start_uses_its_settings_and_forgets_when_stopped) {
  mw3server::StartSettings settings;
  settings.min_players = 4;
  settings.timer = seconds(30);
  settings.ready_timer = seconds(10);
  LobbyStart start(settings);
  start.update(3, true, kBegin);
  EXPECT(!start.is_timer_running());
  start.update(4, true, kBegin);
  EXPECT(start.time_left(kBegin) == seconds(10));
  start.stop();
  EXPECT(!start.is_timer_running() && !start.is_shortened());
  start.update(4, false, kBegin + seconds(5));
  EXPECT(start.time_left(kBegin + seconds(5)) == seconds(30));
}
