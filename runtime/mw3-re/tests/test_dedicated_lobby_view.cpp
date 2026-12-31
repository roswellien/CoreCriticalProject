// What a pilot reads about the start of a dedicated round (dedicated_lobby_view.h).
#include <string>
#include <vector>

#include "check.h"
#include "mech3/dedicated_lobby_view.h"

namespace {
znet::DedicatedLobbyState lobby_with(size_t player_count) {
  znet::DedicatedLobbyState state;
  state.min_players = 2;
  for (size_t i = 0; i < player_count; ++i) {
    state.players.push_back({static_cast<uint32_t>(i + 1), {}});
  }
  return state;
}

mech3::DedicatedStartLine line_with(uint32_t ms_left) {
  znet::DedicatedLobbyState state = lobby_with(2);
  state.is_timer_running = true;
  state.ms_left = ms_left;
  return mech3::dedicated_start_line(state);
}
}  // namespace

TEST(dedicated_lobby_view_says_how_many_are_missing) {
  EXPECT(mech3::dedicated_start_line(lobby_with(1)).text == "Waiting for 1 more player");
  EXPECT(mech3::dedicated_start_line(lobby_with(2)).text.empty());
  znet::DedicatedLobbyState four = lobby_with(1);
  four.min_players = 4;
  EXPECT(mech3::dedicated_start_line(four).text == "Waiting for 3 more players");
  EXPECT(mech3::dedicated_start_line({}).text.empty());
}

TEST(dedicated_lobby_view_warns_in_the_last_seconds) {
  EXPECT(line_with(60000).text == "Round starts in 60 s" && !line_with(60000).is_warning);
  EXPECT(line_with(5001).text == "Round starts in 6 s" && !line_with(5001).is_warning);
  EXPECT(line_with(5000).text == "Starts in 5" && line_with(5000).is_warning);
  EXPECT(line_with(1).text == "Starts in 1" && line_with(1).seconds_left == 1);
  EXPECT(line_with(0).text == "Starting..." && line_with(0).is_warning);
}

TEST(dedicated_lobby_view_ready_needs_a_timer_and_a_place) {
  znet::DedicatedLobbyState state = lobby_with(2);
  state.players[1].activity = znet::DedicatedLobbyActivity::kReady;
  EXPECT(!mech3::is_dedicated_pilot_ready(state, 1) && mech3::is_dedicated_pilot_ready(state, 2));
  EXPECT(mech3::can_dedicated_pilot_be_ready(state, 1));
  EXPECT(!mech3::can_dedicated_pilot_be_ready(state, 3));
  state.min_players = 0;
  EXPECT(!mech3::can_dedicated_pilot_be_ready(state, 1));
}

TEST(dedicated_lobby_view_counts_the_loaded_players) {
  using Stage = znet::DedicatedLoadStage;
  std::vector<znet::DedicatedPilotLoad> loads = {
      {1, Stage::kLoaded, 100}, {2, Stage::kLoading, 40}, {3, Stage::kLoaded, 100}};
  EXPECT(mech3::dedicated_load_line(loads) == "2 of 3 players loaded.");
  loads[1].stage = Stage::kNotAwaited;
  EXPECT(mech3::dedicated_load_line(loads) == "2 of 2 players loaded.");
  loads[0].stage = Stage::kNotAwaited;
  EXPECT(mech3::dedicated_load_line(loads).empty());  // nobody else to wait for
  EXPECT(mech3::dedicated_load_line({}).empty());
}

TEST(dedicated_lobby_view_ready_box_shows_a_press_at_once) {
  mech3::DedicatedReadyBox box;
  EXPECT(!box.is_checked(false, 0.1f) && box.is_checked(true, 0.1f));

  box.press(false);
  EXPECT(!box.is_checked(true, 0.5f));  // the server has not answered yet
  EXPECT(box.is_checked(true, 0.6f));   // it never did: as the server has it

  // Checked and taken back at once. The answer to the first press comes late.
  box.press(true);
  box.press(false);
  EXPECT(!box.is_checked(false, 0.1f));
  EXPECT(!box.is_checked(true, 0.1f));
  EXPECT(!box.is_checked(false, 0.1f));

  box.press(true);
  box.reset();
  EXPECT(!box.is_checked(false, 0.0f));
}
