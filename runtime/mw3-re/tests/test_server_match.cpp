#include <array>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <vector>

#include "check.h"
#include "server/match.h"

namespace {

using mw3server::checked_increment_tick;
using mw3server::Match;
using mw3server::Outcome;
using mw3server::Phase;
using mw3server::Result;
using mw3server::RoundResult;

constexpr uint64_t kMaxGeneration = std::numeric_limits<uint64_t>::max();
constexpr uint64_t kMaxSequence = std::numeric_limits<uint64_t>::max();
constexpr uint64_t kMaxTick = std::numeric_limits<uint64_t>::max();

void activate_round(Match& match, uint32_t first_pilot, uint32_t second_pilot) {
  EXPECT(match.begin_loading({first_pilot, second_pilot}) == Result::kOk);
  const uint64_t gen = match.generation();
  EXPECT(match.acknowledge_pilot_loaded(gen, first_pilot) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(gen, second_pilot) == Result::kOk);
  EXPECT(match.mark_world_ready(gen) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
}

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

TEST(server_match_input_admission_sequences_and_payload_validation_split) {
  Match match;

  // Input is rejected outside active play.
  EXPECT(match.validate_input(1, 11, 1) == Result::kInvalidPhase);
  EXPECT(match.admit_input(1, 11, 1) == Result::kInvalidPhase);

  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.validate_input(1, 11, 1) == Result::kInvalidPhase);
  EXPECT(match.admit_input(1, 11, 1) == Result::kInvalidPhase);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(1, 22) == Result::kOk);
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  // Invalid sender or non-positive sequence is rejected without mutating state.
  EXPECT(match.admit_input(1, 0, 1) == Result::kInvalidPilotId);
  EXPECT(match.admit_input(1, 99, 1) == Result::kUnknownPilot);
  EXPECT(match.admit_input(1, 11, 0) == Result::kInvalidSequence);
  EXPECT(match.last_input_sequence(11) == 0);
  EXPECT(match.last_input_sequence(22) == 0);
  EXPECT(match.last_input_sequence(99) == 0);

  // Both pilots independently start at sequence 1.
  EXPECT(match.admit_input(1, 11, 1) == Result::kOk);
  EXPECT(match.admit_input(1, 22, 1) == Result::kOk);
  EXPECT(match.last_input_sequence(11) == 1);
  EXPECT(match.last_input_sequence(22) == 1);

  // Callers can pre-validate admission before validating payload so a bad payload
  // does not commit the sequence.
  EXPECT(match.validate_input(1, 11, 2) == Result::kOk);
  EXPECT(match.last_input_sequence(11) == 1);
  EXPECT(match.admit_input(1, 11, 2) == Result::kOk);
  EXPECT(match.last_input_sequence(11) == 2);

  // Duplicate and reordered sequences are rejected without mutating accepted state.
  EXPECT(match.admit_input(1, 11, 5) == Result::kOk);
  EXPECT(match.last_input_sequence(11) == 5);
  EXPECT(match.validate_input(1, 11, 5) == Result::kDuplicateSequence);
  EXPECT(match.admit_input(1, 11, 5) == Result::kDuplicateSequence);
  EXPECT(match.validate_input(1, 11, 3) == Result::kOutOfOrderSequence);
  EXPECT(match.admit_input(1, 11, 3) == Result::kOutOfOrderSequence);
  EXPECT(match.last_input_sequence(11) == 5);

  // Sequence ceiling accepts UINT64_MAX once and then refuses wrap or further input
  // for that pilot while leaving the other pilot unaffected.
  EXPECT(match.admit_input(1, 11, kMaxSequence) == Result::kOk);
  EXPECT(match.last_input_sequence(11) == kMaxSequence);
  EXPECT(match.admit_input(1, 11, 0) == Result::kInvalidSequence);
  EXPECT(match.admit_input(1, 11, 1) == Result::kSequenceExhausted);
  EXPECT(match.admit_input(1, 11, kMaxSequence) == Result::kSequenceExhausted);
  EXPECT(match.last_input_sequence(11) == kMaxSequence);

  EXPECT(match.admit_input(1, 22, 2) == Result::kOk);
  EXPECT(match.last_input_sequence(22) == 2);
}

TEST(server_match_tick_progression_and_checked_exhaustion) {
  Match match;

  EXPECT(match.tick() == 0);
  EXPECT(match.advance_tick(1) == Result::kInvalidPhase);

  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.tick() == 0);
  EXPECT(match.advance_tick(1) == Result::kInvalidPhase);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(1, 22) == Result::kOk);
  EXPECT(match.mark_world_ready(1) == Result::kOk);

  // Only current generation in active play advances the tick one step at a time.
  EXPECT(match.advance_tick(0) == Result::kStaleGeneration);
  EXPECT(match.advance_tick(2) == Result::kStaleGeneration);
  EXPECT(match.tick() == 0);

  EXPECT(match.advance_tick(1) == Result::kOk);
  EXPECT(match.tick() == 1);
  EXPECT(match.advance_tick(1) == Result::kOk);
  EXPECT(match.tick() == 2);

  // Checked increment helper handles the 64-bit tick ceiling without wrapping.
  uint64_t next_tick = 0;
  EXPECT(checked_increment_tick(0, next_tick) == Result::kOk);
  EXPECT(next_tick == 1);

  EXPECT(checked_increment_tick(kMaxTick - 1, next_tick) == Result::kOk);
  EXPECT(next_tick == kMaxTick);

  next_tick = 42;
  EXPECT(checked_increment_tick(kMaxTick, next_tick) == Result::kTickExhausted);
  EXPECT(next_tick == 42);
}

TEST(server_match_completion_winner_draw_freeze_and_rejections) {
  Match match;

  EXPECT(!match.has_result());
  EXPECT(match.result().outcome == Outcome::kNone);
  EXPECT(match.finish_with_winner(1, 11) == Result::kInvalidPhase);
  EXPECT(match.finish_draw(1) == Result::kInvalidPhase);
  EXPECT(match.return_to_lobby(1) == Result::kInvalidPhase);

  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.finish_with_winner(1, 11) == Result::kInvalidPhase);
  EXPECT(match.finish_draw(1) == Result::kInvalidPhase);
  EXPECT(match.return_to_lobby(1) == Result::kInvalidPhase);

  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(1, 22) == Result::kOk);
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.admit_input(1, 11, 1) == Result::kOk);
  EXPECT(match.advance_tick(1) == Result::kOk);
  EXPECT(match.advance_tick(1) == Result::kOk);
  EXPECT(match.return_to_lobby(1) == Result::kInvalidPhase);

  // Invalid winner IDs (zero or non-participating) and stale generations are rejected.
  // Zero winner must never be silently treated as a draw.
  EXPECT(match.finish_with_winner(1, 0) == Result::kInvalidPilotId);
  EXPECT(match.finish_with_winner(1, 99) == Result::kUnknownPilot);
  EXPECT(match.finish_with_winner(0, 11) == Result::kStaleGeneration);
  EXPECT(match.finish_with_winner(2, 11) == Result::kStaleGeneration);
  EXPECT(match.finish_draw(0) == Result::kStaleGeneration);
  EXPECT(match.finish_draw(2) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(!match.has_result());

  // Finish with a participating winner and freeze the result.
  EXPECT(match.finish_with_winner(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.has_result());
  const RoundResult& winner_result = match.result();
  EXPECT(winner_result.generation == 1);
  EXPECT(winner_result.final_tick == 2);
  EXPECT(winner_result.outcome == Outcome::kWinner);
  EXPECT(winner_result.winner_pilot_id == 22);

  // Repeated finish, late input, tick advance, cancel, and new round are all rejected
  // without mutating the frozen result.
  EXPECT(match.finish_with_winner(1, 11) == Result::kInvalidPhase);
  EXPECT(match.finish_draw(1) == Result::kInvalidPhase);
  EXPECT(match.validate_input(1, 11, 2) == Result::kInvalidPhase);
  EXPECT(match.admit_input(1, 11, 2) == Result::kInvalidPhase);
  EXPECT(match.advance_tick(1) == Result::kInvalidPhase);
  EXPECT(match.cancel_round(1) == Result::kInvalidPhase);
  EXPECT(match.begin_loading({11, 22}) == Result::kInvalidPhase);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.tick() == 2);
  EXPECT(match.last_input_sequence(11) == 1);
  EXPECT(match.result().outcome == Outcome::kWinner);
  EXPECT(match.result().winner_pilot_id == 22);

  // Stale return_to_lobby is rejected; current generation clears to lobby.
  EXPECT(match.return_to_lobby(0) == Result::kStaleGeneration);
  EXPECT(match.return_to_lobby(2) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kCompleted);

  EXPECT(match.return_to_lobby(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(match.tick() == 0);
  EXPECT(!match.has_result());
  EXPECT(match.result().outcome == Outcome::kNone);
  EXPECT(match.result().winner_pilot_id == 0);
  EXPECT(match.bound_pilot_count() == 0);

  // Explicit draw path and host reset from completed state.
  activate_round(match, 11, 22);
  EXPECT(match.generation() == 2);
  EXPECT(match.advance_tick(2) == Result::kOk);
  EXPECT(match.finish_draw(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.has_result());
  EXPECT(match.result().generation == 2);
  EXPECT(match.result().final_tick == 1);
  EXPECT(match.result().outcome == Outcome::kDraw);
  EXPECT(match.result().winner_pilot_id == 0);
  EXPECT(match.cancel_round(2) == Result::kInvalidPhase);
  EXPECT(match.phase() == Phase::kCompleted);

  match.reset_host();
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 2);
  EXPECT(!match.has_result());
  EXPECT(match.tick() == 0);
}

TEST(server_match_departures_in_each_state_and_duplicate_post_completion) {
  Match match;

  // Lobby: departure is rejected without state change.
  EXPECT(match.record_pilot_departure(1, 11) == Result::kInvalidPhase);

  // Loading: unrelated and stale departures are ignored; bound departure aborts without victory.
  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
  EXPECT(match.record_pilot_departure(0, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(2, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(1, 0) == Result::kInvalidPilotId);
  EXPECT(match.record_pilot_departure(1, 99) == Result::kUnknownPilot);
  EXPECT(match.phase() == Phase::kLoading);

  EXPECT(match.record_pilot_departure(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 1);
  EXPECT(!match.has_result());
  EXPECT(match.bound_pilot_count() == 0);

  // Active: unrelated and stale departures are ignored; bound departure aborts without victory.
  activate_round(match, 11, 22);
  EXPECT(match.generation() == 2);
  EXPECT(match.admit_input(2, 11, 4) == Result::kOk);
  EXPECT(match.advance_tick(2) == Result::kOk);
  EXPECT(match.record_pilot_departure(1, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(2, 99) == Result::kUnknownPilot);
  EXPECT(match.phase() == Phase::kActive);

  EXPECT(match.record_pilot_departure(2, 11) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 2);
  EXPECT(!match.has_result());
  EXPECT(match.tick() == 0);
  EXPECT(match.last_input_sequence(11) == 0);

  // Completed: retain frozen result across unrelated, stale, first, and duplicate departures;
  // clear only when the last distinct bound pilot departs.
  activate_round(match, 11, 22);
  EXPECT(match.generation() == 3);
  EXPECT(match.advance_tick(3) == Result::kOk);
  EXPECT(match.finish_with_winner(3, 11) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);

  EXPECT(match.record_pilot_departure(2, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(3, 99) == Result::kUnknownPilot);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.departed_pilot_count() == 0);

  EXPECT(match.record_pilot_departure(3, 11) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.has_result());
  EXPECT(match.result().winner_pilot_id == 11);
  EXPECT(match.departed_pilot_count() == 1);
  EXPECT(match.is_pilot_departed(11));
  EXPECT(!match.is_pilot_departed(22));

  // Duplicate departure for pilot 11 must not count as the second pilot or clear the result.
  EXPECT(match.record_pilot_departure(3, 11) == Result::kAlreadyDeparted);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.has_result());
  EXPECT(match.result().winner_pilot_id == 11);
  EXPECT(match.departed_pilot_count() == 1);

  // Last distinct departure clears transient state and returns to lobby.
  EXPECT(match.record_pilot_departure(3, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == 3);
  EXPECT(!match.has_result());
  EXPECT(match.bound_pilot_count() == 0);
  EXPECT(match.departed_pilot_count() == 0);
  EXPECT(match.record_pilot_departure(3, 22) == Result::kInvalidPhase);
}

TEST(server_match_consecutive_rounds_isolate_identical_pilot_ids) {
  Match match;

  // Round 1 with pilots 11 and 22.
  activate_round(match, 11, 22);
  EXPECT(match.generation() == 1);
  EXPECT(match.admit_input(1, 11, 1) == Result::kOk);
  EXPECT(match.admit_input(1, 11, 10) == Result::kOk);
  EXPECT(match.admit_input(1, 22, 1) == Result::kOk);
  EXPECT(match.advance_tick(1) == Result::kOk);
  EXPECT(match.advance_tick(1) == Result::kOk);
  EXPECT(match.finish_with_winner(1, 11) == Result::kOk);
  EXPECT(match.return_to_lobby(1) == Result::kOk);

  // Round 2 reuses the exact same pilot IDs 11 and 22 with generation 2.
  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.generation() == 2);
  EXPECT(match.tick() == 0);
  EXPECT(!match.has_result());
  EXPECT(match.last_input_sequence(11) == 0);
  EXPECT(match.last_input_sequence(22) == 0);
  EXPECT(match.departed_pilot_count() == 0);

  // Delayed generation 1 departure during round 2 loading is rejected.
  EXPECT(match.record_pilot_departure(1, 11) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kLoading);

  EXPECT(match.acknowledge_pilot_loaded(2, 11) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(2, 22) == Result::kOk);
  EXPECT(match.mark_world_ready(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  // Delayed generation 1 input with a fresh sequence (1 or 11) for reused pilot ID 11
  // must be rejected without mutating round 2 sequence state.
  EXPECT(match.validate_input(1, 11, 1) == Result::kStaleGeneration);
  EXPECT(match.admit_input(1, 11, 1) == Result::kStaleGeneration);
  EXPECT(match.admit_input(1, 11, 11) == Result::kStaleGeneration);
  EXPECT(match.last_input_sequence(11) == 0);

  // Delayed generation 1 tick, finish, and departure are all rejected in round 2.
  EXPECT(match.advance_tick(1) == Result::kStaleGeneration);
  EXPECT(match.finish_with_winner(1, 11) == Result::kStaleGeneration);
  EXPECT(match.finish_draw(1) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(1, 22) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.tick() == 0);

  // Round 2 accepts fresh sequence 1 for both reused pilot IDs and finishes cleanly.
  EXPECT(match.admit_input(2, 11, 1) == Result::kOk);
  EXPECT(match.admit_input(2, 22, 1) == Result::kOk);
  EXPECT(match.advance_tick(2) == Result::kOk);
  EXPECT(match.finish_draw(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.result().generation == 2);
  EXPECT(match.result().outcome == Outcome::kDraw);

  // Delayed generation 1 return and departure cannot disturb round 2's frozen result.
  EXPECT(match.return_to_lobby(1) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(1, 11) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kCompleted);

  EXPECT(match.return_to_lobby(2) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.high_water_generation() == 2);
}
