#include "server/match.h"

#include <limits>

namespace mw3server {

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
  for (size_t i = 0; i < kRequiredPilotCount; ++i) {
    pilots_[i].id = pilot_ids[i];
    pilots_[i].loaded = false;
  }
  return Result::kOk;
}

Result Match::acknowledge_pilot_loaded(uint64_t generation, uint32_t pilot_id) {
  if (phase_ != Phase::kLoading) {
    return Result::kInvalidPhase;
  }

  const bool is_current_generation = (generation != 0 && generation == current_generation_);
  if (!is_current_generation) {
    return Result::kStaleGeneration;
  }

  if (pilot_id == 0) {
    return Result::kInvalidPilotId;
  }

  PilotSlot* slot = find_pilot_slot(pilot_id);
  if (slot == nullptr) {
    return Result::kUnknownPilot;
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

  const bool is_current_generation = (generation != 0 && generation == current_generation_);
  if (!is_current_generation) {
    return Result::kStaleGeneration;
  }

  if (world_ready_) {
    return Result::kAlreadyAcknowledged;
  }

  world_ready_ = true;
  maybe_activate();
  return Result::kOk;
}

Result Match::fail_loading(uint64_t generation) {
  if (phase_ != Phase::kLoading) {
    return Result::kInvalidPhase;
  }

  const bool is_current_generation = (generation != 0 && generation == current_generation_);
  if (!is_current_generation) {
    return Result::kStaleGeneration;
  }

  clear_transient_state();
  return Result::kOk;
}

Result Match::cancel_round(uint64_t generation) {
  const bool is_cancellable_phase = (phase_ == Phase::kLoading || phase_ == Phase::kActive);
  if (!is_cancellable_phase) {
    return Result::kInvalidPhase;
  }

  const bool is_current_generation = (generation != 0 && generation == current_generation_);
  if (!is_current_generation) {
    return Result::kStaleGeneration;
  }

  clear_transient_state();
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

bool Match::is_bound_pilot(uint32_t pilot_id) const {
  return find_pilot_slot(pilot_id) != nullptr;
}

bool Match::is_pilot_loaded(uint32_t pilot_id) const {
  const PilotSlot* slot = find_pilot_slot(pilot_id);
  return slot != nullptr && slot->loaded;
}

std::array<uint32_t, Match::kRequiredPilotCount> Match::bound_pilots() const {
  std::array<uint32_t, kRequiredPilotCount> ids{};
  for (size_t i = 0; i < kRequiredPilotCount; ++i) {
    ids[i] = pilots_[i].id;
  }
  return ids;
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

bool Match::all_pilots_loaded() const {
  for (const PilotSlot& slot : pilots_) {
    if (slot.id == 0 || !slot.loaded) {
      return false;
    }
  }
  return true;
}

void Match::maybe_activate() {
  if (phase_ == Phase::kLoading && world_ready_ && all_pilots_loaded()) {
    phase_ = Phase::kActive;
  }
}

void Match::clear_transient_state() {
  phase_ = Phase::kLobby;
  current_generation_ = 0;
  world_ready_ = false;
  for (PilotSlot& slot : pilots_) {
    slot.id = 0;
    slot.loaded = false;
  }
}

}  // namespace mw3server
