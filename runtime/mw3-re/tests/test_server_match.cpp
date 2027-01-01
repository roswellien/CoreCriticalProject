#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <numeric>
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
constexpr DedicatedSession::PeerExit kLost = DedicatedSession::PeerExit::kLost;
constexpr DedicatedSession::PeerExit kQuit = DedicatedSession::PeerExit::kQuit;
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
  EXPECT(match.bound_pilots().empty());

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
  std::vector<uint32_t> too_many(Match::kMostPilots + 1);
  std::iota(too_many.begin(), too_many.end(), 1);
  EXPECT(match.begin_loading(too_many) == Result::kInvalidPilotCount);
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
  EXPECT((match.bound_pilots() == std::vector<uint32_t>{11, 22}));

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

TEST(server_match_activates_only_when_every_pilot_has_loaded) {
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
  EXPECT(match.is_pilot_awaited(101) && !match.is_pilot_awaited(202));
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
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.acknowledge_pilot_loaded(2, 202) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
}

TEST(server_match_starts_without_pilots_it_was_told_not_to_wait_for) {
  Match match;
  EXPECT(match.stop_waiting_for(1, 11) == Result::kInvalidPhase);
  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.stop_waiting_for(2, 11) == Result::kStaleGeneration);
  EXPECT(match.stop_waiting_for(1, 33) == Result::kUnknownPilot);
  EXPECT(match.stop_waiting_for(1, 11) == Result::kOk);
  EXPECT(!match.is_pilot_awaited(11) && match.is_pilot_awaited(22));
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.stop_waiting_for(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive && match.loaded_pilot_count() == 0);
  EXPECT(match.stop_waiting_for(1, 22) == Result::kInvalidPhase);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);  // it joins
}

TEST(server_match_waits_for_departed_pilots_until_told_otherwise) {
  Match match;
  EXPECT(match.begin_loading({11, 22}) == Result::kOk);
  EXPECT(match.mark_world_ready(1) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(1, 11) == Result::kOk);

  // Gone and back.
  EXPECT(match.record_pilot_departure(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.record_pilot_return(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading && match.is_pilot_awaited(22));

  EXPECT(match.record_pilot_departure(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);
  EXPECT(match.stop_waiting_for(1, 22) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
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

    // The other one leaves for good and a new one joins; the old id is unknown then.
    EXPECT(match.remove_departed_pilot(round, 11) == Result::kNotDeparted);
    EXPECT(match.remove_departed_pilot(round, 0) == Result::kInvalidPilotId);
    EXPECT(match.remove_departed_pilot(round + 1, 22) == Result::kStaleGeneration);
    EXPECT(match.remove_departed_pilot(round, 22) == Result::kOk);
    EXPECT(match.remove_departed_pilot(round, 22) == Result::kUnknownPilot);
    EXPECT(match.add_pilot(round, 0) == Result::kInvalidPilotId);
    EXPECT(match.add_pilot(round, 11) == Result::kDuplicatePilotId);
    EXPECT(match.add_pilot(round + 1, 33) == Result::kStaleGeneration);
    EXPECT(match.add_pilot(round, 33) == Result::kOk);
    EXPECT((match.bound_pilots() == std::vector<uint32_t>{11, 33}));
    EXPECT(match.record_pilot_return(round, 22) == Result::kUnknownPilot);
    EXPECT(match.acknowledge_pilot_loaded(round, 33) == Result::kOk);
    EXPECT(match.phase() == phase);
    EXPECT(match.cancel_round(round) == Result::kOk);
    EXPECT(match.record_pilot_return(round, 11) == Result::kInvalidPhase);
  }
}

TEST(server_match_starts_with_as_many_pilots_as_there_are) {
  Match match;
  std::vector<uint32_t> pilots(Match::kMostPilots);
  std::iota(pilots.begin(), pilots.end(), 101);
  EXPECT(match.begin_loading(pilots) == Result::kOk);
  const uint64_t round = match.generation();
  EXPECT(match.bound_pilots() == pilots);
  EXPECT(match.add_pilot(round, 500) == Result::kInvalidPilotCount);
  EXPECT(match.mark_world_ready(round) == Result::kOk);
  // All but three have loaded. One is stuck, one comes back, and one leaves for good.
  for (size_t i = 3; i < pilots.size(); ++i) {
    EXPECT(match.acknowledge_pilot_loaded(round, pilots[i]) == Result::kOk);
  }
  EXPECT(match.stop_waiting_for(round, pilots[0]) == Result::kOk);
  EXPECT(match.record_pilot_departure(round, pilots[1]) == Result::kOk);
  EXPECT(match.record_pilot_return(round, pilots[1]) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(round, pilots[1]) == Result::kOk);
  EXPECT(match.record_pilot_departure(round, pilots[2]) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading);  // it may still come back
  EXPECT(match.remove_departed_pilot(round, pilots[2]) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  // One that joins now holds nothing up, and can win.
  EXPECT(match.add_pilot(round, 500) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive && !match.is_pilot_loaded(500));
  EXPECT(match.finish_with_winner(round, pilots[2]) == Result::kUnknownPilot);
  EXPECT(match.finish_with_winner(round, 500) == Result::kOk);
}

// Returning is no moment without that pilot: the start must go on waiting for it.
TEST(server_match_waits_for_the_last_pilot_that_returns) {
  Match match;
  EXPECT(match.begin_loading({1, 2}) == Result::kOk);
  const uint64_t round = match.generation();
  EXPECT(match.mark_world_ready(round) == Result::kOk);
  EXPECT(match.acknowledge_pilot_loaded(round, 1) == Result::kOk);
  EXPECT(match.record_pilot_departure(round, 2) == Result::kOk);
  EXPECT(match.record_pilot_return(round, 2) == Result::kOk);
  EXPECT(match.phase() == Phase::kLoading && match.is_pilot_awaited(2));
  // A round that everybody has left goes on, and a new pilot can join it.
  for (uint32_t pilot : {1u, 2u}) {
    EXPECT(match.record_pilot_departure(round, pilot) == Result::kOk);
    EXPECT(match.remove_departed_pilot(round, pilot) == Result::kOk);
  }
  EXPECT(match.phase() == Phase::kActive && match.bound_pilot_count() == 0);
  EXPECT(match.add_pilot(round, 3) == Result::kOk);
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
  EXPECT(session.on_disconnect(peer_c, kLost, 300) == 0);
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
  const uint32_t departed_b = session.on_disconnect(peer_b, kLost, 300);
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
  const uint32_t departed_a = session.on_disconnect(peer_a, kLost, 300);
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
  const uint32_t departed_d = session.on_disconnect(peer_d, kLost, 300);
  EXPECT(departed_d == id_d);
  EXPECT(match.record_pilot_departure(round2, departed_d) == Result::kOk);
  EXPECT(match.phase() == Phase::kActive);
  EXPECT(!match.has_result());

  EXPECT(session.on_disconnect(peer_c, kLost, 300) == id_c);
  EXPECT(session.active());
  EXPECT(session.admitted_count() == 0);
  EXPECT(session.pending_count() == 0);
  EXPECT(session.roster().empty());
}

// A session with a running round. Alpha and Beta are pilots 1 and 2.
struct RunningRound {
  static constexpr uint32_t kHoldMs = 1000;
  DedicatedSession session;
  int peers[8] = {};
  znet::DedicatedReturnKey alpha_key = {}, beta_key = {};

  explicit RunningRound(uint32_t max_players = 2, bool has_late_join = true,
                        bool has_respawn = true) {
    SessionDesc desc;
    desc.name = "Places";
    desc.max_players = max_players;
    EXPECT(session.open(desc, 5000, kHoldMs, has_late_join));
    EXPECT(admit(0, "Alpha") == 1 && admit(1, "Beta") == 2);
    znet::DedicatedRoundLoad load;
    load.generation = 7;
    load.map_key = 0x100;
    load.pilot_ids = {1, 2};
    load.rules.has_respawn = has_respawn;
    EXPECT(session.begin_round_load(load));
    alpha_key = session.round_load_for(&peers[0]).return_key;
    beta_key = session.round_load_for(&peers[1]).return_key;
  }

  // The refusal, or kNone and the peer's id in peer_player_id.
  RefusalReason join(int peer, const std::string& name, const znet::DedicatedReturnKey& key = {}) {
    EXPECT(session.on_connect(&peers[peer], 100));
    const RefusalReason hello = session.on_hello(&peers[peer], kDedicatedBaseProtocol, true,
                                                 kDedicatedProtocolVersion, key);
    const RefusalReason refusal =
        hello != RefusalReason::kNone ? hello
                                      : session.on_register(&peers[peer], name, name).refusal;
    if (refusal != RefusalReason::kNone) session.on_disconnect(&peers[peer], kLost, 100);
    return refusal;
  }
  uint32_t admit(int peer, const std::string& name, const znet::DedicatedReturnKey& key = {}) {
    EXPECT(join(peer, name, key) == RefusalReason::kNone);
    EXPECT(session.on_match_query(&peers[peer], sdlfe::kDedicatedRoundProtocolVersion));
    return session.peer_player_id(&peers[peer]);
  }
  void leave(int peer, DedicatedSession::PeerExit exit, uint32_t now_ms) {
    session.on_disconnect(&peers[peer], exit, now_ms);
  }
  // The changes since the last call, each as "event pilot place".
  std::string changes() {
    std::string text;
    znet::DedicatedPlaceChange change;
    while (session.receive_place_change(&change)) {
      EXPECT(change.generation == 7);
      const char* const names[] = {"away", "returned", "left", "joined"};
      text += std::string(names[static_cast<int>(change.event)]) + " " +
              std::to_string(change.pilot_id) + " " + std::to_string(change.place) + ";";
    }
    return text;
  }
};

// A bad random source shows itself by zeros. By chance, a sound one would give
// a word of zeros in one of 250,000 runs of this test.
TEST(server_match_dedicated_session_return_keys_are_random) {
  int zero_words = 0;
  for (int i = 0; i < 2000; ++i) {
    const RunningRound round;
    for (const znet::DedicatedReturnKey& key : {round.alpha_key, round.beta_key}) {
      for (size_t at = 0; at < key.size(); at += 4) {
        if (std::all_of(&key[at], &key[at] + 4, [](uint8_t byte) { return byte == 0; })) {
          ++zero_words;
        }
      }
    }
  }
  EXPECT(zero_words == 0);
}

TEST(server_match_dedicated_session_holds_the_place_of_a_lost_pilot) {
  RunningRound round;
  DedicatedSession& session = round.session;
  EXPECT(round.alpha_key != round.beta_key);
  EXPECT(round.alpha_key != znet::DedicatedReturnKey{});
  EXPECT(round.beta_key != znet::DedicatedReturnKey{});
  EXPECT(round.changes().empty());

  round.leave(1, kLost, 5000);
  EXPECT(round.changes() == "away 2 1;");
  EXPECT(session.admitted_count() == 1);

  // Neither a stranger, nor the pilot's name, nor a wrong key gets the place.
  znet::DedicatedReturnKey wrong_key = round.beta_key;
  wrong_key.back() ^= 1;
  EXPECT(round.join(2, "Gamma") == RefusalReason::kFull);
  EXPECT(round.join(2, "Beta") == RefusalReason::kFull);
  EXPECT(round.join(2, "Beta", wrong_key) == RefusalReason::kFull);
  EXPECT(round.changes().empty());

  // The key does, whatever name comes with it, and the pilot is the same one.
  EXPECT(round.admit(3, "Somebody", round.beta_key) == 2);
  EXPECT(session.roster().size() == 2 && session.roster()[1].short_name == "Beta");
  EXPECT(session.join_round(&round.peers[3]));
  EXPECT(!session.join_round(&round.peers[3]));  // once for each connection
  EXPECT(round.changes() == "returned 2 1;");
  const znet::DedicatedRoundLoad load = session.round_load_for(&round.peers[3]);
  EXPECT(load.generation == 7 && load.map_key == 0x100);
  EXPECT(load.pilot_ids[0] == 1 && load.pilot_ids[1] == 2 && load.return_key == round.beta_key);
  EXPECT(session.accept_load_result(&round.peers[3], 7, true));

  // Both pilots may be away at once. The places wait, but not for ever.
  round.leave(3, kLost, 6000);
  round.leave(0, kLost, 6500);
  EXPECT(session.admitted_count() == 0);
  session.free_expired_places(6999);
  EXPECT(round.changes() == "away 2 1;away 1 0;");
  session.free_expired_places(7000);
  session.free_expired_places(7001);
  EXPECT(round.changes() == "left 2 1;");
  EXPECT(round.admit(4, "Alpha", round.alpha_key) == 1);
}

TEST(server_match_dedicated_session_gives_a_free_place_to_the_first_who_asks) {
  // A pilot that quits frees its place at once.
  RunningRound round;
  DedicatedSession& session = round.session;
  round.leave(1, kQuit, 5000);
  EXPECT(round.changes() == "away 2 1;left 2 1;");
  EXPECT((session.round_load_for(&round.peers[0]).pilot_ids == znet::DedicatedPilotIds{1}));
  EXPECT(round.admit(2, "Beta") == 3);  // its name is free too, but not its id
  EXPECT(session.join_round(&round.peers[2]));
  EXPECT(round.changes() == "joined 3 1;");
  const znet::DedicatedRoundLoad load = session.round_load_for(&round.peers[2]);
  EXPECT(load.pilot_ids[0] == 1 && load.pilot_ids[1] == 3);
  EXPECT(load.return_key != round.beta_key && load.return_key != znet::DedicatedReturnKey{});
  // The old key is worth nothing now.
  EXPECT(round.join(3, "Beta", round.beta_key) == RefusalReason::kFull);

  // One that was away for too long is a new pilot like any other. Its mech and its
  // score are gone.
  RunningRound late;
  late.leave(1, kLost, 5000);
  late.session.free_expired_places(5000 + RunningRound::kHoldMs);
  EXPECT(late.changes() == "away 2 1;left 2 1;");
  EXPECT(late.admit(2, "Beta", late.beta_key) == 3);
  EXPECT(late.session.join_round(&late.peers[2]));
  EXPECT(late.changes() == "joined 3 1;");
  EXPECT(late.session.round_load_for(&late.peers[2]).return_key != late.beta_key);
}

// As many as the server allows, in the lowest places that nobody has had in this round.
// Only then those that somebody has left.
TEST(server_match_dedicated_session_lets_pilots_into_a_running_round) {
  RunningRound round(4);
  DedicatedSession& session = round.session;
  EXPECT(round.admit(2, "Gamma") == 3);
  EXPECT((session.peers_in_lobby() == std::vector<void*>{&round.peers[2]}));
  EXPECT(session.join_round(&round.peers[2]));
  EXPECT(session.peers_in_lobby().empty());
  round.leave(0, kQuit, 5000);
  EXPECT(round.admit(3, "Delta") == 4 && session.join_round(&round.peers[3]));
  EXPECT(round.admit(4, "Epsilon") == 5 && session.join_round(&round.peers[4]));
  EXPECT(round.changes() == "joined 3 2;away 1 0;left 1 0;joined 4 3;joined 5 0;");
  EXPECT((session.round_load_for(&round.peers[4]).pilot_ids ==
          znet::DedicatedPilotIds{5, 2, 3, 4}));
  EXPECT(round.join(5, "Zeta") == RefusalReason::kFull);

  // A held place counts as taken. A free one does not.
  round.leave(2, kLost, 6000);
  EXPECT(round.join(5, "Zeta") == RefusalReason::kFull);
  session.free_expired_places(6000 + RunningRound::kHoldMs);
  EXPECT(round.admit(5, "Zeta") == 6 && session.join_round(&round.peers[5]));
  EXPECT(round.changes() == "away 3 2;left 3 2;joined 6 2;");
}

TEST(server_match_dedicated_session_can_keep_new_pilots_for_the_next_round) {
  for (const bool has_respawn : {true, false}) {
    // Without respawn nobody new gets in, whatever the setting says: the first mech would
    // never come.
    RunningRound round(4, !has_respawn, has_respawn);
    DedicatedSession& session = round.session;
    void* const gamma = &round.peers[2];
    session.note_round_begun(6);  // another one
    session.note_round_begun(7);
    EXPECT(round.admit(2, "Gamma") == 3);
    EXPECT(!session.join_round(gamma));
    EXPECT((session.peers_in_lobby() == std::vector<void*>{gamma}));
    EXPECT(session.round_peers(7).size() == 2 && !session.may_steer(gamma, 7));
    // It can say that it is ready for the next one. Those in the round cannot.
    session.set_activity(gamma, znet::DedicatedLobbyActivity::kReady);
    session.set_activity(&round.peers[0], znet::DedicatedLobbyActivity::kReady);
    EXPECT(session.lobby_players()[2].is_ready() && !session.lobby_players()[0].is_ready());

    // Who only lost the connection returns, and even after a long time as a new pilot.
    round.leave(1, kLost, 5000);
    EXPECT(round.admit(3, "Beta", round.beta_key) == 2);
    EXPECT(session.join_round(&round.peers[3]));
    round.leave(3, kLost, 6000);
    session.free_expired_places(6000 + RunningRound::kHoldMs);
    EXPECT(round.admit(4, "Beta", round.beta_key) == 4);
    EXPECT(session.join_round(&round.peers[4]) == has_respawn);
    EXPECT(round.changes() == std::string("away 2 1;returned 2 1;away 2 1;left 2 1;") +
                                  (has_respawn ? "joined 4 1;" : ""));
    EXPECT(!session.join_round(gamma));

    // The next round is for everybody.
    session.end_round(7);
    EXPECT(session.accept_load_result(&round.peers[0], 7, true));
    EXPECT(session.accept_load_result(&round.peers[4], 7, true) == has_respawn);
    EXPECT(session.begin_round_load({8, 0x100, {1, 3, 4}}));
    EXPECT(session.round_peers(8).size() == 3);
  }
}

// It keeps its place, for another try with its key, but it waits in the lobby like others.
TEST(server_match_dedicated_session_has_pilots_whose_load_failed_in_the_lobby) {
  RunningRound round;
  DedicatedSession& session = round.session;
  EXPECT(session.peers_in_lobby().empty());
  EXPECT(session.accept_load_result(&round.peers[0], 7, true));
  EXPECT(session.accept_load_result(&round.peers[1], 7, false));
  EXPECT((session.peers_in_lobby() == std::vector<void*>{&round.peers[1]}));
  session.set_activity(&round.peers[0], znet::DedicatedLobbyActivity::kReady);
  session.set_activity(&round.peers[1], znet::DedicatedLobbyActivity::kReady);
  EXPECT(!session.lobby_players()[0].is_ready() && session.lobby_players()[1].is_ready());
}

// Until the round begins, everybody gets a mech at once.
TEST(server_match_dedicated_session_lets_pilots_into_a_loading_round_without_respawn) {
  RunningRound round(4, true, false);
  EXPECT(round.admit(2, "Gamma") == 3 && round.session.join_round(&round.peers[2]));
  round.session.note_round_begun(7);
  EXPECT(round.admit(3, "Delta") == 4 && !round.session.join_round(&round.peers[3]));
}

TEST(server_match_dedicated_session_begins_only_possible_rounds) {
  RunningRound round(4);
  DedicatedSession& session = round.session;
  session.end_round(7);
  EXPECT(session.accept_load_result(&round.peers[0], 7, true));
  EXPECT(session.accept_load_result(&round.peers[1], 7, true));
  EXPECT(!session.begin_round_load({8, 0x100, {}}));
  EXPECT(!session.begin_round_load({8, 0x100, {1, 1}}));
  EXPECT(!session.begin_round_load({8, 0x100, {1, 2, 3}}));  // there is no third one
  EXPECT(session.begin_round_load({8, 0x100, {0, 2, 0, 1}}));
  EXPECT((session.round_load_for(&round.peers[0]).pilot_ids ==
          znet::DedicatedPilotIds{0, 2, 0, 1}));
}

TEST(server_match_dedicated_session_checks_a_key_again_when_the_pilot_registers) {
  const auto say_hello = [](RunningRound& round, int peer) {
    EXPECT(round.session.on_connect(&round.peers[peer], 100));
    return round.session.on_hello(&round.peers[peer], kDedicatedBaseProtocol, true,
                                  kDedicatedProtocolVersion, round.beta_key);
  };
  const auto register_as = [](RunningRound& round, int peer, const char* name) {
    return round.session.on_register(&round.peers[peer], name, name);
  };

  // Somebody takes the free place between the hello and the names.
  RunningRound taken;
  taken.leave(1, kLost, 5000);
  taken.session.free_expired_places(5000 + RunningRound::kHoldMs);
  EXPECT(say_hello(taken, 2) == RefusalReason::kNone);
  EXPECT(taken.admit(3, "Gamma") == 3);
  EXPECT(taken.session.join_round(&taken.peers[3]));
  EXPECT(register_as(taken, 2, "Beta").refusal == RefusalReason::kFull);

  // The round ends in between.
  RunningRound ended;
  ended.leave(1, kLost, 5000);
  EXPECT(say_hello(ended, 2) == RefusalReason::kNone);
  ended.session.end_round(7);
  EXPECT(register_as(ended, 2, "Beta").member.id == 3);

  // Two connections show the same key: the later one has the place.
  RunningRound twice;
  twice.leave(1, kLost, 5000);
  EXPECT(say_hello(twice, 2) == RefusalReason::kNone);
  EXPECT(say_hello(twice, 3) == RefusalReason::kNone);
  EXPECT(register_as(twice, 2, "Beta").member.id == 2);
  const DedicatedSession::RegisterResult later = register_as(twice, 3, "Beta");
  EXPECT(later.member.id == 2 && later.replaced_peer == &twice.peers[2]);
  EXPECT(twice.session.admitted_count() == 2);
}

TEST(server_match_dedicated_session_holds_places_across_the_clock_wrap) {
  RunningRound round;
  const uint32_t lost_at = UINT32_MAX - 10;
  round.leave(1, kLost, lost_at);
  round.session.free_expired_places(lost_at + RunningRound::kHoldMs - 1);
  EXPECT(round.changes() == "away 2 1;");
  round.session.free_expired_places(lost_at + RunningRound::kHoldMs);
  EXPECT(round.changes() == "left 2 1;");
}

TEST(server_match_dedicated_session_lets_a_pilot_replace_its_own_connection) {
  RunningRound round;
  DedicatedSession& session = round.session;
  EXPECT(session.on_connect(&round.peers[2], 100));
  EXPECT(session.on_hello(&round.peers[2], kDedicatedBaseProtocol, true,
                          kDedicatedProtocolVersion, round.beta_key) == RefusalReason::kNone);
  const DedicatedSession::RegisterResult result =
      session.on_register(&round.peers[2], "Beta", "Beta");
  EXPECT(result.refusal == RefusalReason::kNone && result.member.id == 2);
  EXPECT(result.replaced_peer == &round.peers[1]);
  EXPECT(!session.is_admitted_peer(&round.peers[1]) && session.admitted_count() == 2);
  EXPECT(session.on_match_query(&round.peers[2], sdlfe::kDedicatedRoundProtocolVersion));
  EXPECT(session.join_round(&round.peers[2]));
  EXPECT(round.changes() == "away 2 1;returned 2 1;");
  // The late end of the old connection changes nothing.
  EXPECT(session.on_disconnect(&round.peers[1], kLost, 9000) == 0);
  EXPECT(round.changes().empty() && session.admitted_count() == 2);
}

TEST(server_match_dedicated_session_forgets_places_and_keys_with_the_round) {
  RunningRound round;
  DedicatedSession& session = round.session;
  round.leave(1, kLost, 5000);
  session.end_round(6);
  EXPECT(round.join(2, "Gamma") == RefusalReason::kFull);  // another round's end
  session.end_round(7);
  round.changes();
  EXPECT(round.admit(2, "Beta", round.beta_key) == 3);  // an ordinary newcomer
  EXPECT(!session.join_round(&round.peers[2]));
  EXPECT(round.changes().empty());

  // The next round has new keys.
  EXPECT(session.accept_load_result(&round.peers[0], 7, true));
  EXPECT(session.begin_round_load({8, 0x100, {1, 3}}));
  EXPECT(session.round_load_for(&round.peers[0]).return_key != round.alpha_key);
  EXPECT(!session.begin_round_load({9, 0x100, {1, 3}}));
}

TEST(server_match_dedicated_session_only_loaded_pilots_may_steer) {
  RunningRound round;
  DedicatedSession& session = round.session;
  void* const alpha = &round.peers[0];
  void* const beta = &round.peers[1];
  EXPECT(!session.may_steer(alpha, 7));  // has not answered
  EXPECT(session.accept_load_result(alpha, 7, true));
  EXPECT(session.accept_load_result(beta, 7, false));
  EXPECT(session.may_steer(alpha, 7) && !session.may_steer(beta, 7));
  EXPECT(!session.may_steer(alpha, 8) && !session.may_steer(&round.peers[2], 7));

  // A returning pilot has to load again first.
  round.leave(0, kLost, 5000);
  EXPECT(!session.may_steer(alpha, 7));
  EXPECT(round.admit(3, "Alpha", round.alpha_key) == 1 && session.join_round(&round.peers[3]));
  EXPECT(!session.may_steer(&round.peers[3], 7));
  EXPECT(session.accept_load_result(&round.peers[3], 7, true));
  EXPECT(session.may_steer(&round.peers[3], 7));
  session.end_round(7);
  EXPECT(!session.may_steer(&round.peers[3], 7));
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
