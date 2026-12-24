#include <array>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <vector>

#include "check.h"
#include "server/match.h"

namespace {

using mw3server::Match;
using mw3server::Phase;
using mw3server::Result;

constexpr uint64_t kMaxGeneration = std::numeric_limits<uint64_t>::max();

}  // namespace

TEST(server_match_initial_state_and_non_copyable) {
  static_assert(!std::is_copy_constructible_v<Match>, "Match must not be copy-constructible");
  static_assert(!std::is_copy_assignable_v<Match>, "Match must not be copy-assignable");
  static_assert(!std::is_move_constructible_v<Match>, "Match must not be move-constructible");
  static_assert(!std::is_move_assignable_v<Match>, "Match must not be move-assignable");

  Match match;
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 0);
  EXPECT(!match.world_ready());
  EXPECT(match.bound_pilot_count() == 0);
  EXPECT(match.loaded_pilot_count() == 0);
  EXPECT(!match.is_bound_pilot(0));
  EXPECT(!match.is_bound_pilot(1));
  EXPECT(!match.is_pilot_loaded(1));
  const std::array<uint32_t, Match::kRequiredPilotCount> expected_empty = {0, 0};
  EXPECT(match.bound_pilots() == expected_empty);

  EXPECT(match.acknowledge_pilot_loaded(1, 1) == Result::kInvalidPhase);
  EXPECT(match.mark_world_ready(1) == Result::kInvalidPhase);
  EXPECT(match.fail_loading(1) == Result::kInvalidPhase);
  EXPECT(match.cancel_round(1) == Result::kInvalidPhase);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.high_water_generation() == 0);
}

TEST(server_match_rejects_invalid_pilot_lists_without_changing_state) {
  Match match;

  EXPECT(match.begin_loading({}) == Result::kInvalidPilotCount);
  EXPECT(match.begin_loading({10}) == Result::kInvalidPilotCount);
  EXPECT(match.begin_loading({10, 20, 30}) == Result::kInvalidPilotCount);
  EXPECT(match.begin_loading({0, 20}) == Result::kInvalidPilotId);
  EXPECT(match.begin_loading({10, 0}) == Result::kInvalidPilotId);
  EXPECT(match.begin_loading({0, 0}) == Result::kInvalidPilotId);
  EXPECT(match.begin_loading({10, 10}) == Result::kDuplicatePilotId);

  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 0);
  EXPECT(match.bound_pilot_count() == 0);
  EXPECT(match.loaded_pilot_count() == 0);
  EXPECT(!match.world_ready());
}

TEST(server_match_activates_after_both_pilots_then_world_ready) {
  Match match;

  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.generation() == 1);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.bound_pilot_count() == 2);
  EXPECT(match.loaded_pilot_count() == 0);
  EXPECT(!match.world_ready());
  EXPECT(match.is_bound_pilot(11));
  EXPECT(match.is_bound_pilot(22));
  EXPECT(!match.is_bound_pilot(33));
  EXPECT(!match.is_bound_pilot(0));
  const std::array<uint32_t, Match::kRequiredPilotCount> expected_pilots = {11, 22};
  EXPECT(match.bound_pilots() == expected_pilots);

  EXPECT(match.acknowledge_pilot_loaded(1, 0) == Result::kInvalidPilotId);
  EXPECT(match.acknowledge_pilot_loaded(1, 33) == Result::kUnknownPilot);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.is_pilot_loaded(11));
  EXPECT(!match.is_pilot_loaded(22));
  EXPECT(match.loaded_pilot_count() == 1);

  // A duplicate acknowledgment must be rejected and cannot count for the other pilot.
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kAlreadyAcknowledged);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.loaded_pilot_count() == 1);

  EXPECT(match.acknowledge_pilot_loaded(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.is_pilot_loaded(22));
  EXPECT(match.loaded_pilot_count() == 2);
  EXPECT(!match.world_ready());

  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.world_ready());
  EXPECT(match.generation() == 1);

  EXPECT(match.mark_world_ready(1) == Result::kInvalidPhase);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kInvalidPhase);
}

TEST(server_match_activates_after_world_ready_then_pilots_and_interleaved) {
  Match match;

  // World ready first, then pilots in reverse slot order.
  EXPECT(match.begin_loading({101, 202}) == Result::kOk);
  EXPECT(match.generation() == 1);
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.world_ready());
  EXPECT(match.mark_world_ready(1) == Result::kAlreadyAcknowledged);
  EXPECT(match.phase() == Phase::kLoading);

  EXPECT(match.acknowledge_pilot_loaded(1, 202) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.acknowledge_pilot_loaded(1, 202) == Result::kAlreadyAcknowledged);
  EXPECT(match.phase() == Phase::kLoading);

  EXPECT(match.acknowledge_pilot_loaded(1, 101) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  // Explicit cancellation returns cleanly to lobby while retaining the generation high-water mark.
  EXPECT(match.cancel_round(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.bound_pilot_count() == 0);
  EXPECT(!match.world_ready());

  // Interleaved order: first pilot, then world ready, then second pilot.
  EXPECT(match.begin_loading({101, 202}) == Result::kOk);
  EXPECT(match.generation() == 2);
  EXPECT(match.high_water_generation() == 2);
  EXPECT(match.acknowledge_pilot_loaded(2, 101) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.mark_world_ready(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.acknowledge_pilot_loaded(2, 202) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
}

TEST(server_match_fail_loading_before_and_after_client_readiness) {
  Match match;

  // Server load failure before any client acknowledges.
  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.generation() == 1);
  EXPECT(match.fail_loading(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.bound_pilot_count() == 0);
  EXPECT(match.acknowledge_pilot_loaded(1, 1) == Result::kInvalidPhase);
  EXPECT(match.mark_world_ready(1) == Result::kInvalidPhase);

  // Server load failure after one client acknowledges.
  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.generation() == 2);
  EXPECT(match.acknowledge_pilot_loaded(2, 1) == Result::kOk);
  EXPECT(match.fail_loading(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 2);
  EXPECT(match.loaded_pilot_count() == 0);

  // Server load failure after both clients acknowledge while waiting for world ready.
  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.generation() == 3);
  EXPECT(match.acknowledge_pilot_loaded(3, 1) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(3, 2) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.fail_loading(3) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 3);
  EXPECT(match.bound_pilot_count() == 0);

  // Once active, fail_loading is an invalid phase change.
  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.generation() == 4);
  EXPECT(match.acknowledge_pilot_loaded(4, 1) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(4, 2) == Result::kOk);
  EXPECT(match.mark_world_ready(4) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.fail_loading(4) == Result::kInvalidPhase);
  EXPECT(match.phase() == Phase::kActive);
}

TEST(server_match_rejects_repeated_begin_without_changing_state) {
  Match match;

  EXPECT(match.begin_loading({5, 6}) == Result::kOk);
  EXPECT(match.generation() == 1);
  EXPECT(match.acknowledge_pilot_loaded(1, 5) == Result::kOk);

  // Repeated begin while loading must not disturb bound pilots, load flags or generation.
  EXPECT(match.begin_loading({7, 8}) == Result::kInvalidPhase);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.generation() == 1);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.is_bound_pilot(5));
  EXPECT(match.is_bound_pilot(6));
  EXPECT(!match.is_bound_pilot(7));
  EXPECT(match.is_pilot_loaded(5));

  EXPECT(match.acknowledge_pilot_loaded(1, 6) == Result::kOk);
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  // Repeated begin while active must also be rejected without changing state.
  EXPECT(match.begin_loading({7, 8}) == Result::kInvalidPhase);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.generation() == 1);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.is_bound_pilot(5));
  EXPECT(match.is_bound_pilot(6));
}

TEST(server_match_rejects_stale_and_future_generations) {
  Match match;

  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.generation() == 1);
  EXPECT(match.acknowledge_pilot_loaded(1, 1) == Result::kOk);
  EXPECT(match.cancel_round(1) == Result::kOk);

  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.generation() == 2);

  // Stale generation 1, zero generation, and future generation 3 must all be rejected.
  const uint64_t invalid_generations[] = {0, 1, 3};
  for (uint64_t bad_generation : invalid_generations) {
    EXPECT(match.acknowledge_pilot_loaded(bad_generation, 1) == Result::kStaleGeneration);
    EXPECT(match.acknowledge_pilot_loaded(bad_generation, 2) == Result::kStaleGeneration);
    EXPECT(match.mark_world_ready(bad_generation) == Result::kStaleGeneration);
    EXPECT(match.fail_loading(bad_generation) == Result::kStaleGeneration);
    EXPECT(match.cancel_round(bad_generation) == Result::kStaleGeneration);
  }

  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.generation() == 2);
  EXPECT(match.loaded_pilot_count() == 0);
  EXPECT(!match.world_ready());

  // Completing round 2 with generation 2 works normally.
  EXPECT(match.acknowledge_pilot_loaded(2, 1) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(2, 2) == Result::kOk);
  EXPECT(match.mark_world_ready(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  // Stale cancellation cannot abort the active generation 2 round.
  EXPECT(match.cancel_round(1) == Result::kStaleGeneration);
  EXPECT(match.cancel_round(0) == Result::kStaleGeneration);
  EXPECT(match.cancel_round(3) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kActive);
}

TEST(server_match_host_reset_clears_transient_state_and_retains_generation) {
  Match match;

  EXPECT(match.begin_loading({10, 20}) == Result::kOk);
  EXPECT(match.generation() == 1);
  EXPECT(match.acknowledge_pilot_loaded(1, 10) == Result::kOk);
  EXPECT(match.mark_world_ready(1) == Result::kOk);

  match.reset_host();
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.bound_pilot_count() == 0);
  EXPECT(match.loaded_pilot_count() == 0);
  EXPECT(!match.world_ready());
  EXPECT(match.acknowledge_pilot_loaded(1, 20) == Result::kInvalidPhase);

  EXPECT(match.begin_loading({10, 20}) == Result::kOk);
  EXPECT(match.generation() == 2);
  EXPECT(match.high_water_generation() == 2);
  EXPECT(match.acknowledge_pilot_loaded(2, 10) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(2, 20) == Result::kOk);
  EXPECT(match.mark_world_ready(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  match.reset_host();
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 2);
  EXPECT(match.bound_pilot_count() == 0);

  // Repeated host reset in lobby is a no-op and preserves generation history.
  match.reset_host();
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.high_water_generation() == 2);
}

TEST(server_match_refuses_generation_exhaustion_without_recycling) {
  Match match(kMaxGeneration - 1);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == kMaxGeneration - 1);

  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.generation() == kMaxGeneration);
  EXPECT(match.high_water_generation() == kMaxGeneration);

  EXPECT(match.cancel_round(kMaxGeneration) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == kMaxGeneration);

  EXPECT(match.begin_loading({1, 2}) == Result::kGenerationExhausted);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == kMaxGeneration);
  EXPECT(match.bound_pilot_count() == 0);

  match.reset_host();
  EXPECT(match.begin_loading({1, 2}) == Result::kGenerationExhausted);
  EXPECT(match.high_water_generation() == kMaxGeneration);
}
