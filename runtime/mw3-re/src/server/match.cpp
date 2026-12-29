#include "server/match.h"

#include <algorithm>
#include <limits>

namespace mw3server {

Result checked_increment_tick(uint64_t current_tick, uint64_t& next_tick) {
  const uint64_t max_tick = std::numeric_limits<uint64_t>::max();
  if (current_tick == max_tick) {
    return Result::kTickExhausted;
  }

  next_tick = current_tick + 1;
  return Result::kOk;
}

Match::Match(uint64_t initial_high_water_generation)
    : high_water_generation_(initial_high_water_generation) {}

Result Match::begin_loading(const std::vector<uint32_t>& pilot_ids) {
  if (phase_ != Phase::kLobby) {
    return Result::kInvalidPhase;
  }

  const uint64_t max_generation = std::numeric_limits<uint64_t>::max();
  if (high_water_generation_ == max_generation) {
    return Result::kGenerationExhausted;
  }

  if (pilot_ids.size() != kRequiredPilotCount) {
    return Result::kInvalidPilotCount;
  }

  for (uint32_t pilot_id : pilot_ids) {
    if (pilot_id == 0) {
      return Result::kInvalidPilotId;
    }
  }

  for (size_t i = 0; i < pilot_ids.size(); ++i) {
    for (size_t j = i + 1; j < pilot_ids.size(); ++j) {
      if (pilot_ids[i] == pilot_ids[j]) {
        return Result::kDuplicatePilotId;
      }
    }
  }

  ++high_water_generation_;
  current_generation_ = high_water_generation_;
  phase_ = Phase::kLoading;
  world_ready_ = false;
  tick_ = 0;
  result_ = RoundResult{};
  for (size_t i = 0; i < kRequiredPilotCount; ++i) {
    pilots_[i] = PilotSlot{};
    pilots_[i].id = pilot_ids[i];
  }
  return Result::kOk;
}

Result Match::acknowledge_pilot_loaded(uint64_t generation, uint32_t pilot_id) {
  if (!is_loading_or_active()) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  if (pilot_id == 0) {
    return Result::kInvalidPilotId;
  }

  PilotSlot* slot = find_pilot_slot(pilot_id);
  if (slot == nullptr) {
    return Result::kUnknownPilot;
  }

  if (slot->departed) {
    return Result::kAlreadyDeparted;
  }

  if (slot->loaded) {
    return Result::kAlreadyAcknowledged;
  }

  slot->loaded = true;
  maybe_activate();
  return Result::kOk;
}

Result Match::mark_world_ready(uint64_t generation) {
  if (phase_ != Phase::kLoading) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  if (world_ready_) {
    return Result::kAlreadyAcknowledged;
  }

  world_ready_ = true;
  maybe_activate();
  return Result::kOk;
}

Result Match::stop_waiting_for(uint64_t generation, uint32_t pilot_id) {
  if (phase_ != Phase::kLoading) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  PilotSlot* slot = find_pilot_slot(pilot_id);
  if (slot == nullptr) {
    return Result::kUnknownPilot;
  }

  slot->is_given_up = true;
  maybe_activate();
  return Result::kOk;
}

Result Match::activate_if_possible(uint64_t generation) {
  if (phase_ != Phase::kLoading) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  maybe_activate();
  return Result::kOk;
}

Result Match::fail_loading(uint64_t generation) {
  if (phase_ != Phase::kLoading) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  clear_transient_state();
  return Result::kOk;
}

Result Match::cancel_round(uint64_t generation) {
  if (!is_loading_or_active()) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  clear_transient_state();
  return Result::kOk;
}

Result Match::validate_input(uint64_t generation, uint32_t pilot_id, uint64_t sequence) const {
  if (phase_ != Phase::kActive) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  if (pilot_id == 0) {
    return Result::kInvalidPilotId;
  }

  const PilotSlot* slot = find_pilot_slot(pilot_id);
  if (slot == nullptr) {
    return Result::kUnknownPilot;
  }

  if (slot->departed) {
    return Result::kAlreadyDeparted;
  }

  if (sequence == 0) {
    return Result::kInvalidSequence;
  }

  const uint64_t max_sequence = std::numeric_limits<uint64_t>::max();
  if (slot->last_input_sequence == max_sequence) {
    return Result::kSequenceExhausted;
  }

  if (sequence == slot->last_input_sequence) {
    return Result::kDuplicateSequence;
  }

  if (sequence < slot->last_input_sequence) {
    return Result::kOutOfOrderSequence;
  }

  return Result::kOk;
}

Result Match::admit_input(uint64_t generation, uint32_t pilot_id, uint64_t sequence) {
  const Result validation = validate_input(generation, pilot_id, sequence);
  if (validation != Result::kOk) {
    return validation;
  }

  PilotSlot* slot = find_pilot_slot(pilot_id);
  slot->last_input_sequence = sequence;
  return Result::kOk;
}

Result Match::advance_tick(uint64_t generation) {
  if (phase_ != Phase::kActive) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  uint64_t next_tick = tick_;
  const Result increment_result = checked_increment_tick(tick_, next_tick);
  if (increment_result != Result::kOk) {
    return increment_result;
  }

  tick_ = next_tick;
  return Result::kOk;
}

Result Match::finish_with_winner(uint64_t generation, uint32_t winner_pilot_id) {
  if (phase_ != Phase::kActive) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  if (winner_pilot_id == 0) {
    return Result::kInvalidPilotId;
  }

  if (find_pilot_slot(winner_pilot_id) == nullptr) {
    return Result::kUnknownPilot;
  }

  phase_ = Phase::kCompleted;
  result_.generation = current_generation_;
  result_.final_tick = tick_;
  result_.outcome = Outcome::kWinner;
  result_.winner_pilot_id = winner_pilot_id;
  return Result::kOk;
}

Result Match::finish_draw(uint64_t generation) {
  if (phase_ != Phase::kActive) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  phase_ = Phase::kCompleted;
  result_.generation = current_generation_;
  result_.final_tick = tick_;
  result_.outcome = Outcome::kDraw;
  result_.winner_pilot_id = 0;
  return Result::kOk;
}

Result Match::return_to_lobby(uint64_t generation) {
  if (phase_ != Phase::kCompleted) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  clear_transient_state();
  return Result::kOk;
}

Result Match::record_pilot_departure(uint64_t generation, uint32_t pilot_id) {
  if (phase_ == Phase::kLobby) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  if (pilot_id == 0) {
    return Result::kInvalidPilotId;
  }

  PilotSlot* slot = find_pilot_slot(pilot_id);
  if (slot == nullptr) {
    return Result::kUnknownPilot;
  }

  if (slot->departed) {
    return Result::kAlreadyDeparted;
  }

  slot->departed = true;
  slot->loaded = false;
  if (phase_ == Phase::kCompleted && all_pilots_departed()) {
    clear_transient_state();
  }
  return Result::kOk;
}

Result Match::record_pilot_return(uint64_t generation, uint32_t pilot_id) {
  return replace_departed_pilot(generation, pilot_id, pilot_id);
}

Result Match::replace_departed_pilot(uint64_t generation, uint32_t departed_id,
                                     uint32_t new_id) {
  if (!is_loading_or_active()) {
    return Result::kInvalidPhase;
  }

  if (!is_current_generation(generation)) {
    return Result::kStaleGeneration;
  }

  if (departed_id == 0 || new_id == 0) {
    return Result::kInvalidPilotId;
  }

  PilotSlot* slot = find_pilot_slot(departed_id);
  if (slot == nullptr) {
    return Result::kUnknownPilot;
  }

  if (!slot->departed) {
    return Result::kNotDeparted;
  }

  const bool is_other_pilots_id = new_id != departed_id && find_pilot_slot(new_id) != nullptr;
  if (is_other_pilots_id) {
    return Result::kDuplicatePilotId;
  }

  *slot = PilotSlot{};
  slot->id = new_id;
  return Result::kOk;
}

void Match::reset_host() {
  clear_transient_state();
}

size_t Match::bound_pilot_count() const {
  size_t count = 0;
  for (const PilotSlot& slot : pilots_) {
    if (slot.id != 0) {
      ++count;
    }
  }
  return count;
}

size_t Match::loaded_pilot_count() const {
  size_t count = 0;
  for (const PilotSlot& slot : pilots_) {
    if (slot.id != 0 && slot.loaded) {
      ++count;
    }
  }
  return count;
}

size_t Match::departed_pilot_count() const {
  size_t count = 0;
  for (const PilotSlot& slot : pilots_) {
    if (slot.id != 0 && slot.departed) {
      ++count;
    }
  }
  return count;
}

bool Match::is_bound_pilot(uint32_t pilot_id) const {
  return find_pilot_slot(pilot_id) != nullptr;
}

bool Match::is_pilot_loaded(uint32_t pilot_id) const {
  const PilotSlot* slot = find_pilot_slot(pilot_id);
  return slot != nullptr && slot->loaded;
}

bool Match::is_pilot_departed(uint32_t pilot_id) const {
  const PilotSlot* slot = find_pilot_slot(pilot_id);
  return slot != nullptr && slot->departed;
}

bool Match::is_pilot_awaited(uint32_t pilot_id) const {
  const PilotSlot* slot = find_pilot_slot(pilot_id);
  return phase_ == Phase::kLoading && slot != nullptr && is_awaited(*slot);
}

uint64_t Match::last_input_sequence(uint32_t pilot_id) const {
  const PilotSlot* slot = find_pilot_slot(pilot_id);
  return slot != nullptr ? slot->last_input_sequence : 0;
}

std::array<uint32_t, Match::kRequiredPilotCount> Match::bound_pilots() const {
  std::array<uint32_t, kRequiredPilotCount> ids{};
  for (size_t i = 0; i < kRequiredPilotCount; ++i) {
    ids[i] = pilots_[i].id;
  }
  return ids;
}

bool Match::is_current_generation(uint64_t generation) const {
  return generation != 0 && generation == current_generation_;
}

bool Match::is_loading_or_active() const {
  return phase_ == Phase::kLoading || phase_ == Phase::kActive;
}

Match::PilotSlot* Match::find_pilot_slot(uint32_t pilot_id) {
  if (pilot_id == 0) {
    return nullptr;
  }
  for (PilotSlot& slot : pilots_) {
    if (slot.id == pilot_id) {
      return &slot;
    }
  }
  return nullptr;
}

const Match::PilotSlot* Match::find_pilot_slot(uint32_t pilot_id) const {
  if (pilot_id == 0) {
    return nullptr;
  }
  for (const PilotSlot& slot : pilots_) {
    if (slot.id == pilot_id) {
      return &slot;
    }
  }
  return nullptr;
}

bool Match::all_pilots_departed() const {
  for (const PilotSlot& slot : pilots_) {
    if (slot.id == 0 || !slot.departed) {
      return false;
    }
  }
  return true;
}

bool Match::is_awaited(const PilotSlot& slot) {
  return !slot.loaded && !slot.departed && !slot.is_given_up;
}

void Match::maybe_activate() {
  const bool is_complete = std::none_of(pilots_.begin(), pilots_.end(), is_awaited);
  if (phase_ == Phase::kLoading && world_ready_ && is_complete) {
    phase_ = Phase::kActive;
  }
}

void Match::clear_transient_state() {
  phase_ = Phase::kLobby;
  current_generation_ = 0;
  world_ready_ = false;
  tick_ = 0;
  result_ = RoundResult{};
  pilots_ = {};
}

}  // namespace mw3server
