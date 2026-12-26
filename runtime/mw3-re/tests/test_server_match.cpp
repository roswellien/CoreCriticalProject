#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

#include "check.h"
#include "frontend/sdl/dedicated_session.h"
#include "gamez/znetwork/znet_session.h"
#include "server/match.h"

namespace {

using mw3server::checked_increment_tick;
using mw3server::Match;
using mw3server::Outcome;
using mw3server::Phase;
using mw3server::Result;
using mw3server::RoundResult;
using sdlfe::DedicatedSession;
using sdlfe::kDedicatedBaseProtocol;
using sdlfe::kDedicatedProtocolVersion;
using znet::RefusalReason;
using znet::SessionDesc;
using znet::Transport;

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

uint32_t admit_pilot(DedicatedSession& session, void* peer, uint32_t now_ms,
                     const std::string& short_name, const std::string& long_name) {
  EXPECT(session.on_connect(peer, now_ms));
  EXPECT(session.on_hello(peer, kDedicatedBaseProtocol, true, kDedicatedProtocolVersion) ==
         RefusalReason::kNone);
  const DedicatedSession::RegisterResult registered =
      session.on_register(peer, short_name, long_name);
  EXPECT(registered.refusal == RefusalReason::kNone);
  const uint32_t resolved_id = session.peer_player_id(peer);
  EXPECT(resolved_id != 0);
  EXPECT(registered.member.id == resolved_id);
  EXPECT(session.is_admitted_peer(peer));
  return resolved_id;
}

std::vector<uint32_t> roster_pilot_ids(const DedicatedSession& session) {
  const std::vector<Transport::Member> roster = session.roster();
  std::vector<uint32_t> ids;
  ids.reserve(roster.size());
  for (const Transport::Member& member : roster) {
    ids.push_back(member.id);
  }
  return ids;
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
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kAlreadyAcknowledged);
}

TEST(server_match_activates_with_the_first_pilot_and_lets_the_second_join) {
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
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.acknowledge_pilot_loaded(1, 202) == Result::kAlreadyAcknowledged);
  EXPECT(match.loaded_pilot_count() == 1);

  EXPECT(match.acknowledge_pilot_loaded(1, 101) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.loaded_pilot_count() == 2);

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
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.acknowledge_pilot_loaded(2, 202) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
}

TEST(server_match_starts_without_pilots_only_when_its_world_is_ready) {
  Match match;
  EXPECT(match.activate_without_pilots(1) == Result::kInvalidPhase);
  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.activate_without_pilots(1) == Result::kInvalidPhase);
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.activate_without_pilots(2) == Result::kStaleGeneration);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.activate_without_pilots(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive && match.loaded_pilot_count() == 0);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
}

TEST(server_match_goes_on_through_departures_returns_and_replacements) {
  Match match;
  for (const bool is_active : {false, true}) {
    EXPECT(match.begin_loading({11, 22}) == Result::kOk);
    const uint64_t round = match.generation();
    const Phase phase = is_active ? Phase::kActive : Phase::kLoading;
    EXPECT(match.acknowledge_pilot_loaded(round, 11) == Result::kOk);
    EXPECT(match.acknowledge_pilot_loaded(round, 22) == Result::kOk);
    if (is_active) {
      EXPECT(match.mark_world_ready(round) == Result::kOk);
      EXPECT(match.admit_input(round, 11, 50) == Result::kOk);
      EXPECT(match.admit_input(round, 22, 70) == Result::kOk);
      EXPECT(match.advance_tick(round) == Result::kOk);
    }

    // Everybody is gone, and the round is still there.
    EXPECT(match.record_pilot_return(round, 11) == Result::kNotDeparted);
    EXPECT(match.record_pilot_departure(round, 11) == Result::kOk);
    EXPECT(match.record_pilot_departure(round, 11) == Result::kAlreadyDeparted);
    EXPECT(match.record_pilot_departure(round, 22) == Result::kOk);
    EXPECT(match.phase() == phase && match.generation() == round);
    EXPECT(match.departed_pilot_count() == 2 && match.loaded_pilot_count() == 0);
    EXPECT(match.acknowledge_pilot_loaded(round, 11) == Result::kAlreadyDeparted);
    if (is_active) {
      EXPECT(match.admit_input(round, 11, 51) == Result::kAlreadyDeparted);
      EXPECT(match.advance_tick(round) == Result::kOk && match.tick() == 2);
    }

    // One pilot returns to its own place and loads again.
    EXPECT(match.record_pilot_return(round + 1, 11) == Result::kStaleGeneration);
    EXPECT(match.record_pilot_return(round, 99) == Result::kUnknownPilot);
    EXPECT(match.record_pilot_return(round, 11) == Result::kOk);
    EXPECT(!match.is_pilot_departed(11) && !match.is_pilot_loaded(11));
    EXPECT(match.acknowledge_pilot_loaded(round, 11) == Result::kOk);
    if (is_active) EXPECT(match.admit_input(round, 11, 1) == Result::kOk);

    // A new pilot takes the other place; the old id is unknown from then on.
    EXPECT(match.replace_departed_pilot(round, 11, 33) == Result::kNotDeparted);
    EXPECT(match.replace_departed_pilot(round, 22, 0) == Result::kInvalidPilotId);
    EXPECT(match.replace_departed_pilot(round, 22, 11) == Result::kDuplicatePilotId);
    EXPECT(match.replace_departed_pilot(round, 22, 33) == Result::kOk);
    const std::array<uint32_t, Match::kRequiredPilotCount> expected_pilots = {11, 33};
    EXPECT(match.bound_pilots() == expected_pilots);
    EXPECT(match.record_pilot_return(round, 22) == Result::kUnknownPilot);
    EXPECT(match.acknowledge_pilot_loaded(round, 33) == Result::kOk);
    EXPECT(match.phase() == phase);
    EXPECT(match.cancel_round(round) == Result::kOk);
    EXPECT(match.record_pilot_return(round, 11) == Result::kInvalidPhase);
  }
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

  // Loading: unrelated and stale departures are ignored; a bound one leaves the round loading.
  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);
  EXPECT(match.record_pilot_departure(0, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(2, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(1, 0) == Result::kInvalidPilotId);
  EXPECT(match.record_pilot_departure(1, 99) == Result::kUnknownPilot);
  EXPECT(match.phase() == Phase::kLoading);

  EXPECT(match.record_pilot_departure(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.generation() == 1);
  EXPECT(!match.has_result());
  EXPECT(match.bound_pilot_count() == 2);
  EXPECT(match.cancel_round(1) == Result::kOk);

  // Active: unrelated and stale departures are ignored; a bound one gives nobody the victory.
  activate_round(match, 11, 22);
  EXPECT(match.generation() == 2);
  EXPECT(match.admit_input(2, 11, 4) == Result::kOk);
  EXPECT(match.advance_tick(2) == Result::kOk);
  EXPECT(match.record_pilot_departure(1, 11) == Result::kStaleGeneration);
  EXPECT(match.record_pilot_departure(2, 99) == Result::kUnknownPilot);
  EXPECT(match.phase() == Phase::kActive);

  EXPECT(match.record_pilot_departure(2, 11) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.generation() == 2);
  EXPECT(!match.has_result());
  EXPECT(match.tick() == 1);
  EXPECT(match.cancel_round(2) == Result::kOk);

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

TEST(server_match_dedicated_session_admission_disconnect_and_slot_reuse) {
  DedicatedSession session;
  Match match;
  int peer_slots[4] = {};
  void* const peer_a = &peer_slots[0];
  void* const peer_b = &peer_slots[1];
  void* const peer_c = &peer_slots[2];
  void* const peer_d = &peer_slots[3];

  SessionDesc desc;
  desc.name = "Dedicated Duel";
  desc.max_players = 2;
  EXPECT(session.open(desc));
  EXPECT(session.active());
  EXPECT(session.admitted_count() == 0);
  EXPECT(session.pending_count() == 0);
  EXPECT(session.roster().empty());

  // One admitted pilot is not enough to start a 2-pilot round (no host member).
  const uint32_t id_a = admit_pilot(session, peer_a, 100, "Alpha", "Alpha");
  EXPECT(session.admitted_count() == 1);
  EXPECT(match.begin_loading(roster_pilot_ids(session)) == Result::kInvalidPilotCount);
  EXPECT(match.phase() == Phase::kLobby);

  const uint32_t id_b = admit_pilot(session, peer_b, 110, "Beta", "Beta");
  EXPECT(id_a == 1);
  EXPECT(id_b == 2);
  EXPECT(session.admitted_count() == 2);
  EXPECT(session.pending_count() == 0);

  const std::vector<Transport::Member> initial_roster = session.roster();
  EXPECT(initial_roster.size() == 2);
  if (initial_roster.size() == 2) {
    EXPECT(initial_roster[0].id == id_a);
    EXPECT(initial_roster[0].short_name == "Alpha");
    EXPECT(initial_roster[1].id == id_b);
    EXPECT(initial_roster[1].short_name == "Beta");
  }

  // At 2/2 capacity, a third peer is refused as full and stays pending with no pilot ID,
  // and an admitted peer cannot register a second time.
  EXPECT(session.on_connect(peer_c, 120));
  EXPECT(session.pending_count() == 1);
  EXPECT(session.on_hello(peer_c, kDedicatedBaseProtocol, true, kDedicatedProtocolVersion) ==
         RefusalReason::kFull);
  EXPECT(!session.is_admitted_peer(peer_c));
  EXPECT(session.peer_player_id(peer_c) == 0);

  const DedicatedSession::RegisterResult duplicate_reg =
      session.on_register(peer_a, "AlphaTwo", "AlphaTwo");
  EXPECT(duplicate_reg.refusal == RefusalReason::kAlreadyRegistered);
  EXPECT(duplicate_reg.member.id == 0);
  EXPECT(session.admitted_count() == 2);
  EXPECT(session.peer_player_id(peer_a) == id_a);

  // Round 1 uses only admitted roster IDs; pending peer_c is rejected during loading and play.
  EXPECT(match.begin_loading(roster_pilot_ids(session)) == Result::kOk);
  const uint64_t round1 = match.generation();
  EXPECT(round1 == 1);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_c)) ==
         Result::kInvalidPilotId);
  EXPECT(match.loaded_pilot_count() == 0);

  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_a)) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_b)) == Result::kOk);
  EXPECT(match.mark_world_ready(round1) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  EXPECT(match.validate_input(round1, session.peer_player_id(peer_c), 1) ==
         Result::kInvalidPilotId);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_c), 1) == Result::kInvalidPilotId);
  EXPECT(session.on_disconnect(peer_c) == 0);
  EXPECT(session.pending_count() == 0);
  EXPECT(session.admitted_count() == 2);

  EXPECT(match.admit_input(round1, session.peer_player_id(peer_a), 1) == Result::kOk);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_b), 1) == Result::kOk);
  EXPECT(match.advance_tick(round1) == Result::kOk);
  EXPECT(match.finish_with_winner(round1, session.peer_player_id(peer_a)) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.result().winner_pilot_id == id_a);

  // Beta disconnects after completion: frozen result remains while Alpha is still connected,
  // and another peer can reconnect under the reused name "Beta" with a fresh pilot ID.
  const uint32_t departed_b = session.on_disconnect(peer_b);
  EXPECT(departed_b == id_b);
  EXPECT(!session.is_admitted_peer(peer_b));
  EXPECT(session.peer_player_id(peer_b) == 0);
  EXPECT(session.admitted_count() == 1);
  EXPECT(match.record_pilot_departure(round1, departed_b) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.departed_pilot_count() == 1);

  const uint32_t id_d = admit_pilot(session, peer_d, 200, "Beta", "Beta Rejoined");
  EXPECT(id_d != 0);
  EXPECT(id_d != id_a);
  EXPECT(id_d != id_b);
  EXPECT(session.admitted_count() == 2);
  const std::vector<Transport::Member> rejoined_roster = session.roster();
  EXPECT(rejoined_roster.size() == 2);
  if (rejoined_roster.size() == 2) {
    EXPECT(rejoined_roster[0].id == id_a);
    EXPECT(rejoined_roster[0].short_name == "Alpha");
    EXPECT(rejoined_roster[1].id == id_d);
    EXPECT(rejoined_roster[1].short_name == "Beta");
  }
  EXPECT(!match.is_bound_pilot(id_d));
  EXPECT(match.record_pilot_departure(round1, id_d) == Result::kUnknownPilot);
  EXPECT(match.phase() == Phase::kCompleted);

  // Alpha departs, clearing the completed round back to lobby; peer_c rejoins as "Alpha".
  const uint32_t departed_a = session.on_disconnect(peer_a);
  EXPECT(departed_a == id_a);
  EXPECT(match.record_pilot_departure(round1, departed_a) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(!match.has_result());

  const uint32_t id_c = admit_pilot(session, peer_c, 220, "Alpha", "Alpha Rejoined");
  EXPECT(id_c != 0);
  EXPECT(id_c != id_d);
  EXPECT(id_c != id_a);
  EXPECT(session.admitted_count() == 2);

  // Round 2 rejects departed peers and old-generation acknowledgments and inputs.
  EXPECT(match.begin_loading(roster_pilot_ids(session)) == Result::kOk);
  const uint64_t round2 = match.generation();
  EXPECT(round2 == 2);
  EXPECT(match.acknowledge_pilot_loaded(round2, session.peer_player_id(peer_b)) ==
         Result::kInvalidPilotId);
  EXPECT(match.acknowledge_pilot_loaded(round2, id_b) == Result::kUnknownPilot);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_d)) ==
         Result::kStaleGeneration);
  EXPECT(match.loaded_pilot_count() == 0);

  EXPECT(match.acknowledge_pilot_loaded(round2, session.peer_player_id(peer_d)) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(round2, session.peer_player_id(peer_c)) == Result::kOk);
  EXPECT(match.mark_world_ready(round2) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  EXPECT(match.admit_input(round2, session.peer_player_id(peer_b), 1) == Result::kInvalidPilotId);
  EXPECT(match.admit_input(round2, id_b, 1) == Result::kUnknownPilot);
  EXPECT(match.validate_input(round1, session.peer_player_id(peer_d), 1) ==
         Result::kStaleGeneration);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_d), 1) == Result::kStaleGeneration);
  EXPECT(match.last_input_sequence(id_d) == 0);

  // The round survives a disconnect; draining all peers leaves the host active.
  const uint32_t departed_d = session.on_disconnect(peer_d);
  EXPECT(departed_d == id_d);
  EXPECT(match.record_pilot_departure(round2, departed_d) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(!match.has_result());

  EXPECT(session.on_disconnect(peer_c) == id_c);
  EXPECT(session.active());
  EXPECT(session.admitted_count() == 0);
  EXPECT(session.pending_count() == 0);
  EXPECT(session.roster().empty());
}

TEST(server_match_dedicated_session_close_reopen_reuses_ids_with_new_generation) {
  DedicatedSession session;
  Match match;
  int peer_slots[4] = {};
  void* const peer_a = &peer_slots[0];
  void* const peer_b = &peer_slots[1];
  void* const peer_c = &peer_slots[2];
  void* const peer_d = &peer_slots[3];

  SessionDesc desc;
  desc.name = "Dedicated Reboot";
  desc.max_players = 2;
  EXPECT(session.open(desc));

  // First session lifetime: admit pilots 1 and 2 and finish Round 1.
  const uint32_t id_a = admit_pilot(session, peer_a, 100, "Alpha", "Alpha");
  const uint32_t id_b = admit_pilot(session, peer_b, 110, "Beta", "Beta");
  EXPECT(id_a == 1);
  EXPECT(id_b == 2);

  EXPECT(match.begin_loading(roster_pilot_ids(session)) == Result::kOk);
  const uint64_t round1 = match.generation();
  EXPECT(round1 == 1);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_a)) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_b)) == Result::kOk);
  EXPECT(match.mark_world_ready(round1) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_a), 1) == Result::kOk);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_b), 1) == Result::kOk);
  EXPECT(match.advance_tick(round1) == Result::kOk);
  EXPECT(match.finish_with_winner(round1, session.peer_player_id(peer_a)) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.result().generation == round1);
  EXPECT(match.result().winner_pilot_id == id_a);

  // Close and reopen the session while retaining Match across the host reset.
  session.close();
  match.reset_host();
  EXPECT(!session.active());
  EXPECT(session.admitted_count() == 0);
  EXPECT(session.roster().empty());
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.generation() == 0);
  EXPECT(match.high_water_generation() == round1);
  EXPECT(!match.has_result());
  EXPECT(match.bound_pilot_count() == 0);

  EXPECT(session.open(desc));
  EXPECT(session.active());
  const uint32_t id_c = admit_pilot(session, peer_c, 300, "Gamma", "Gamma");
  const uint32_t id_d = admit_pilot(session, peer_d, 310, "Delta", "Delta");
  // DedicatedSession resets its ID allocator on close/open, reusing identical pilot IDs 1 and 2.
  EXPECT(id_c == id_a);
  EXPECT(id_d == id_b);
  const std::vector<Transport::Member> reopened_roster = session.roster();
  EXPECT(reopened_roster.size() == 2);
  if (reopened_roster.size() == 2) {
    EXPECT(reopened_roster[0].id == id_c);
    EXPECT(reopened_roster[0].short_name == "Gamma");
    EXPECT(reopened_roster[1].id == id_d);
    EXPECT(reopened_roster[1].short_name == "Delta");
  }

  // Round 2 advances the generation so stale round 1 acks and fresh-sequence inputs on the
  // identical pilot IDs 1 and 2 are rejected without mutating Round 2 state.
  EXPECT(match.begin_loading(roster_pilot_ids(session)) == Result::kOk);
  const uint64_t round2 = match.generation();
  EXPECT(round2 == round1 + 1);
  EXPECT(match.high_water_generation() == round2);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_c)) ==
         Result::kStaleGeneration);
  EXPECT(match.acknowledge_pilot_loaded(round1, session.peer_player_id(peer_d)) ==
         Result::kStaleGeneration);
  EXPECT(match.mark_world_ready(round1) == Result::kStaleGeneration);
  EXPECT(match.loaded_pilot_count() == 0);
  EXPECT(!match.world_ready());

  EXPECT(match.acknowledge_pilot_loaded(round2, session.peer_player_id(peer_c)) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(round2, session.peer_player_id(peer_d)) == Result::kOk);
  EXPECT(match.mark_world_ready(round2) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);

  EXPECT(match.validate_input(round1, session.peer_player_id(peer_c), 1) ==
         Result::kStaleGeneration);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_c), 1) == Result::kStaleGeneration);
  EXPECT(match.admit_input(round1, session.peer_player_id(peer_d), 1) == Result::kStaleGeneration);
  EXPECT(match.last_input_sequence(id_c) == 0);
  EXPECT(match.last_input_sequence(id_d) == 0);

  // Round 2 accepts fresh sequence 1 for both reused pilot IDs and completes cleanly.
  EXPECT(match.admit_input(round2, session.peer_player_id(peer_c), 1) == Result::kOk);
  EXPECT(match.admit_input(round2, session.peer_player_id(peer_d), 1) == Result::kOk);
  EXPECT(match.last_input_sequence(id_c) == 1);
  EXPECT(match.last_input_sequence(id_d) == 1);
  EXPECT(match.advance_tick(round2) == Result::kOk);
  EXPECT(match.finish_with_winner(round2, session.peer_player_id(peer_d)) == Result::kOk);
  EXPECT(match.phase() == Phase::kCompleted);
  EXPECT(match.has_result());
  EXPECT(match.result().generation == round2);
  EXPECT(match.result().final_tick == 1);
  EXPECT(match.result().outcome == Outcome::kWinner);
  EXPECT(match.result().winner_pilot_id == id_d);

  EXPECT(match.return_to_lobby(round2) == Result::kOk);
  EXPECT(match.phase() == Phase::kLobby);
  EXPECT(match.high_water_generation() == round2);
}
