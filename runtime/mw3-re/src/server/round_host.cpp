#include "server/round_host.h"

#include <algorithm>

#include "frontend/sdl/net_enet.h"
#include "gamez/znetwork/znet_session.h"

namespace mw3server {
namespace {

bool contains_pilot_id(const std::vector<uint32_t>& pilot_ids, uint32_t pilot_id) {
  return std::find(pilot_ids.begin(), pilot_ids.end(), pilot_id) != pilot_ids.end();
}

bool is_possible_slot_count(uint32_t max_players) {
  return max_players >= Match::kFewestPilots && max_players <= Match::kMostPilots;
}

}  // namespace

RoundHost::RoundHost(uint64_t initial_high_water_generation)
    : match_(initial_high_water_generation) {}

HostResult RoundHost::request_load(sdlfe::EnetTransport& transport, TimePoint now,
                                   const std::vector<uint32_t>& left_out) {
  if (match_.phase() != Phase::kLobby) {
    return HostResult::kInvalidPhase;
  }

  if (transport.session_mode() != znet::SessionMode::kDedicatedServer) {
    return HostResult::kNotDedicatedSession;
  }

  const znet::SessionDesc desc = transport.session_desc();
  if (!is_possible_slot_count(desc.max_players)) {
    return HostResult::kInvalidSlotCount;
  }

  RosterSnapshot snapshot = take_roster_snapshot(transport);
  if (snapshot.status != HostResult::kOk) {
    return snapshot.status;
  }
  std::vector<uint32_t>& pilot_ids = snapshot.pilot_ids;
  const auto is_left_out = [&left_out](uint32_t id) { return contains_pilot_id(left_out, id); };
  pilot_ids.erase(std::remove_if(pilot_ids.begin(), pilot_ids.end(), is_left_out),
                  pilot_ids.end());

  const Result match_result = match_.begin_loading(snapshot.pilot_ids);
  if (match_result != Result::kOk) {
    return map_match_result(match_result);
  }

  // Bind the active round to this transport lifetime and monotonic load start.
  bound_transport_ = &transport;
  has_load_started_at_ = true;
  load_started_at_ = now;
  load_news_at_.clear();
  stuck_pilots_.clear();
  for (uint32_t pilot_id : snapshot.pilot_ids) load_news_at_[pilot_id] = now;
  return HostResult::kOk;
}

HostResult RoundHost::sync_session(sdlfe::EnetTransport& transport, TimePoint now) {
  const Phase current_phase = match_.phase();
  const RosterSnapshot snapshot = take_roster_snapshot(transport);

  if (current_phase == Phase::kLobby) {
    clear_host_round_state();
    return snapshot.status;
  }

  const uint64_t current_generation = match_.generation();
  const bool wrong_transport = (bound_transport_ != nullptr && bound_transport_ != &transport);

  if (current_phase == Phase::kCompleted) {
    if (wrong_transport || snapshot.status != HostResult::kOk) {
      reset_host();
      return snapshot.status == HostResult::kRosterEnumerationFailed
                 ? HostResult::kRosterEnumerationFailed
                 : HostResult::kAbortedSessionLost;
    }

    // Keep completed results frozen per Match: record only distinct departures
    // of bound pilots until all bound pilots have departed.
    for (uint32_t bound_id : match_.bound_pilots()) {
      if (!match_.is_pilot_departed(bound_id) &&
          !contains_pilot_id(snapshot.pilot_ids, bound_id)) {
        match_.record_pilot_departure(current_generation, bound_id);
        if (match_.phase() == Phase::kLobby) {
          clear_host_round_state();
          return HostResult::kOk;
        }
      }
    }
    return HostResult::kOk;
  }

  // Loading or active round: only the loss of the session itself ends it. Which
  // pilots are connected does not matter here.
  const bool slot_count_valid = is_possible_slot_count(transport.session_desc().max_players);
  if (wrong_transport || snapshot.status != HostResult::kOk || !slot_count_valid) {
    match_.cancel_round(current_generation);
    clear_host_round_state();
    return snapshot.status == HostResult::kRosterEnumerationFailed
               ? HostResult::kRosterEnumerationFailed
               : HostResult::kAbortedSessionLost;
  }

  if (current_phase == Phase::kLoading) {
    if (!match_.world_ready() && is_load_deadline_expired(now)) {
      match_.fail_loading(current_generation);
      clear_host_round_state();
      return HostResult::kLoadDeadlineExpired;
    }
    give_up_absent_pilots(now);
    return finish_loading_signal(Result::kOk);
  }

  return HostResult::kOk;
}

void RoundHost::give_up_absent_pilots(TimePoint now) {
  const uint64_t generation = match_.generation();
  const bool is_limit_reached = now - load_started_at_ >= patience_.limit;
  for (uint32_t pilot_id : match_.bound_pilots()) {
    if (!match_.is_pilot_awaited(pilot_id)) continue;
    const bool is_away = match_.is_pilot_departed(pilot_id);
    const std::chrono::seconds patience = is_away ? kReturnGrace : patience_.stall;
    const bool is_overdue = now - load_news_at_[pilot_id] >= patience;
    if (!is_overdue && !is_limit_reached) continue;
    match_.stop_waiting_for(generation, pilot_id);
    if (!is_away) stuck_pilots_.push_back(pilot_id);
  }
}

void RoundHost::note_load_progress(uint64_t generation, uint32_t pilot_id, TimePoint now) {
  const bool is_current = generation != 0 && generation == match_.generation();
  const bool is_loading = match_.is_pilot_awaited(pilot_id) && !match_.is_pilot_departed(pilot_id);
  if (is_current && is_loading) load_news_at_[pilot_id] = now;
}

HostResult RoundHost::pilot_failed_to_load(uint64_t generation, uint32_t pilot_id) {
  return finish_loading_signal(match_.stop_waiting_for(generation, pilot_id));
}

uint32_t RoundHost::take_stuck_pilot() {
  if (stuck_pilots_.empty()) return 0;
  const uint32_t pilot_id = stuck_pilots_.front();
  stuck_pilots_.erase(stuck_pilots_.begin());
  return pilot_id;
}

HostResult RoundHost::finish_loading_signal(Result match_result) {
  // An active round has no deadline.
  if (match_result == Result::kOk && match_.phase() != Phase::kLoading) {
    stop_load_deadline();
  }
  return map_match_result(match_result);
}

HostResult RoundHost::mark_world_ready(sdlfe::EnetTransport& transport, uint64_t generation,
                                       TimePoint now) {
  if (match_.phase() != Phase::kLoading) {
    return HostResult::kInvalidPhase;
  }

  if (generation == 0 || generation != match_.generation()) {
    return HostResult::kStaleGeneration;
  }

  const HostResult sync_result = sync_session(transport, now);
  if (sync_result != HostResult::kOk) {
    return sync_result;
  }
  return finish_loading_signal(match_.mark_world_ready(generation));
}

HostResult RoundHost::acknowledge_pilot_loaded(sdlfe::EnetTransport& transport,
                                               uint64_t generation, uint32_t pilot_id,
                                               TimePoint now) {
  const bool is_open_round = match_.phase() == Phase::kLoading || match_.phase() == Phase::kActive;
  if (!is_open_round) {
    return HostResult::kInvalidPhase;
  }

  if (generation == 0 || generation != match_.generation()) {
    return HostResult::kStaleGeneration;
  }

  const HostResult sync_result = sync_session(transport, now);
  if (sync_result != HostResult::kOk) {
    return sync_result;
  }
  return finish_loading_signal(match_.acknowledge_pilot_loaded(generation, pilot_id));
}

HostResult RoundHost::pilot_departed(uint64_t generation, uint32_t pilot_id, TimePoint now) {
  const Result result = match_.record_pilot_departure(generation, pilot_id);
  if (result == Result::kOk) load_news_at_[pilot_id] = now;
  return map_match_result(result);
}

HostResult RoundHost::pilot_returned(uint64_t generation, uint32_t pilot_id, TimePoint now) {
  const Result result = match_.record_pilot_return(generation, pilot_id);
  if (result == Result::kOk) load_news_at_[pilot_id] = now;  // it only begins to load
  return map_match_result(result);
}

HostResult RoundHost::pilot_left(uint64_t generation, uint32_t pilot_id) {
  const Result result = match_.remove_departed_pilot(generation, pilot_id);
  if (result == Result::kOk) load_news_at_.erase(pilot_id);
  return finish_loading_signal(result);
}

HostResult RoundHost::pilot_joined(uint64_t generation, uint32_t pilot_id, TimePoint now) {
  const Result result = match_.add_pilot(generation, pilot_id);
  if (result == Result::kOk) load_news_at_[pilot_id] = now;
  return map_match_result(result);
}

HostResult RoundHost::fail_loading(uint64_t generation) {
  const Result match_result = match_.fail_loading(generation);
  if (match_result == Result::kOk) {
    clear_host_round_state();
  }
  return map_match_result(match_result);
}

HostResult RoundHost::cancel_round(uint64_t generation) {
  const Result match_result = match_.cancel_round(generation);
  if (match_result == Result::kOk) {
    clear_host_round_state();
  }
  return map_match_result(match_result);
}

HostResult RoundHost::finish_round(uint64_t generation, uint32_t winner_pilot_id) {
  const bool is_draw = winner_pilot_id == 0;
  return map_match_result(is_draw ? match_.finish_draw(generation)
                                  : match_.finish_with_winner(generation, winner_pilot_id));
}

HostResult RoundHost::return_to_lobby(uint64_t generation) {
  const Result match_result = match_.return_to_lobby(generation);
  if (match_result == Result::kOk) {
    clear_host_round_state();
  }
  return map_match_result(match_result);
}

void RoundHost::reset_host() {
  match_.reset_host();
  clear_host_round_state();
}

RoundHost::RosterSnapshot RoundHost::take_roster_snapshot(sdlfe::EnetTransport& transport) const {
  RosterSnapshot snapshot;
  if (transport.session_mode() != znet::SessionMode::kDedicatedServer) {
    snapshot.status = HostResult::kNotDedicatedSession;
    return snapshot;
  }

  std::vector<znet::Transport::Member> members;
  if (!transport.players(&members)) {
    snapshot.status = HostResult::kRosterEnumerationFailed;
    return snapshot;
  }

  snapshot.pilot_ids.reserve(members.size());
  for (const znet::Transport::Member& member : members) {
    // Only trust server-assigned nonzero unique IDs; never infer identity from
    // occupancy, pilot name, slot position, or packet payloads.
    if (member.id == 0 || contains_pilot_id(snapshot.pilot_ids, member.id)) {
      snapshot.status = HostResult::kInvalidRoster;
      snapshot.pilot_ids.clear();
      return snapshot;
    }
    snapshot.pilot_ids.push_back(member.id);
  }

  snapshot.status = HostResult::kOk;
  return snapshot;
}

bool RoundHost::is_load_deadline_expired(TimePoint now) const {
  if (!has_load_started_at_) {
    return false;
  }
  if (now < load_started_at_) {
    return false;
  }
  return (now - load_started_at_) >= kLoadTimeout;
}

void RoundHost::stop_load_deadline() {
  has_load_started_at_ = false;
  load_started_at_ = TimePoint{};
}

void RoundHost::clear_host_round_state() {
  bound_transport_ = nullptr;
  stop_load_deadline();
}

HostResult RoundHost::map_match_result(Result result) {
  switch (result) {
    case Result::kOk:
      return HostResult::kOk;
    case Result::kInvalidPhase:
      return HostResult::kInvalidPhase;
    case Result::kInvalidPilotCount:
    case Result::kInvalidPilotId:
    case Result::kDuplicatePilotId:
    case Result::kUnknownPilot:
      return HostResult::kInvalidRoster;
    case Result::kGenerationExhausted:
      return HostResult::kGenerationExhausted;
    case Result::kStaleGeneration:
      return HostResult::kStaleGeneration;
    case Result::kAlreadyAcknowledged:
      return HostResult::kAlreadyAcknowledged;
    case Result::kAlreadyDeparted:
      return HostResult::kPilotAway;
    case Result::kInvalidSequence:
    case Result::kDuplicateSequence:
    case Result::kOutOfOrderSequence:
    case Result::kSequenceExhausted:
    case Result::kTickExhausted:
    case Result::kNotDeparted:
      return HostResult::kInvalidPhase;
  }
  return HostResult::kInvalidPhase;
}

}  // namespace mw3server
