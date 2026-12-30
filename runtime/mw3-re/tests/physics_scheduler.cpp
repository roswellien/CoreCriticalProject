#include "physics_scheduler.h"

#include <utility>

namespace physics_scheduler {

namespace {
bool is_supported(const WorkKey& key) {
  if (key.sample == 0) return false;  // no step has that number
  switch (key.phase) {
    case Phase::kActionLists: return key.priority >= 0 && key.priority < kActionListCount;
    case Phase::kObservers: return key.priority == 0;
  }
  return false;
}
}  // namespace

bool operator==(const WorkKey& left, const WorkKey& right) {
  return std::tie(left.sample, left.phase, left.priority) ==
         std::tie(right.sample, right.phase, right.priority);
}

bool operator<(const WorkKey& left, const WorkKey& right) {
  return std::tie(left.sample, left.phase, left.priority) <
         std::tie(right.sample, right.phase, right.priority);
}

Scheduler::Scheduler(Limits limits, Visit visit) : limits_(limits), visit_(std::move(visit)) {}

// The first reason is the useful one: later calls fail because of it.
void Scheduler::stop(Halt reason) {
  if (halt_ == Halt::kNone) halt_ = reason;
}

Scheduler::Slot* Scheduler::find_live(const Dependency& dependency) {
  if (halt_ != Halt::kNone) return nullptr;
  const bool names_a_live_slot = dependency.epoch == epoch_ && dependency.slot < slots_.size() &&
                                 slots_[dependency.slot].live &&
                                 slots_[dependency.slot].generation == dependency.generation;
  if (!names_a_live_slot) {
    stop(Halt::kStaleDependency);
    return nullptr;
  }
  return &slots_[dependency.slot];
}

std::optional<Dependency> Scheduler::add_dependency() {
  if (halt_ != Halt::kNone) return std::nullopt;
  if (slots_.size() - free_slots_.size() == limits_.live_dependencies) {
    stop(Halt::kCapacity);
    return std::nullopt;
  }
  if (free_slots_.empty()) {
    free_slots_.push_back(slots_.size());
    slots_.emplace_back();
  }
  const size_t slot_index = free_slots_.back();
  const uint64_t last_generation = slots_[slot_index].generation;
  if (last_generation == limits_.largest_counter) {
    stop(Halt::kCounterOverflow);
    return std::nullopt;
  }
  free_slots_.pop_back();
  Slot fresh;
  fresh.live = true;
  fresh.generation = last_generation + 1;
  slots_[slot_index] = fresh;
  return Dependency{slot_index, fresh.generation, epoch_};
}

void Scheduler::remove_dependency(const Dependency& dependency) {
  Slot* slot = find_live(dependency);
  if (!slot) return;
  erase_pending(dependency.slot);
  slot->live = false;
  free_slots_.push_back(dependency.slot);
}

void Scheduler::erase_pending(size_t slot_index) {
  Slot& slot = slots_[slot_index];
  if (!slot.pending) return;
  queue_.erase(QueuedRequest{*slot.pending, slot_index});
  ++counts_.queue_erases;
  slot.pending.reset();
  slot.pending_is_stale = false;
}

// During a visit the limit is the visit itself; between advances it is the
// horizon, whose own sample may still be asked about.
bool Scheduler::is_behind(const WorkKey& key) const {
  if (last_visit_ && !(*last_visit_ < key)) return true;
  return !visiting_ && key.sample < horizon_;
}

void Scheduler::request(const Dependency& dependency, const WorkKey& key) {
  Slot* slot = find_live(dependency);
  if (!slot) return;
  if (!is_supported(key)) return stop(Halt::kUnsupportedWork);
  if (visiting_ && key == *last_visit_) return stop(Halt::kCycle);
  if (slot->last_done && *slot->last_done == key) return;
  if (is_behind(key)) return stop(Halt::kPastEvent);

  const bool already_requested = slot->pending && *slot->pending == key && !slot->pending_is_stale;
  if (already_requested) return;
  if (slot->pending_is_stale) ++counts_.retries;
  erase_pending(dependency.slot);
  queue_.insert(QueuedRequest{key, dependency.slot});
  ++counts_.queue_inserts;
  slot->pending = key;
}

void Scheduler::cancel(const Dependency& dependency) {
  if (find_live(dependency)) erase_pending(dependency.slot);
}

void Scheduler::invalidate(const Dependency& dependency) {
  Slot* slot = find_live(dependency);
  if (!slot) return;
  slot->last_done.reset();
  if (slot->pending) slot->pending_is_stale = true;
}

void Scheduler::advance(uint64_t horizon) {
  if (halt_ != Halt::kNone) return;
  if (visiting_) return stop(Halt::kCycle);
  if (horizon < horizon_) return stop(Halt::kHorizonReversed);
  horizon_ = horizon;
  ++counts_.advances;
  // Ends: each visit is later than the last (is_behind), none is past the horizon.
  while (halt_ == Halt::kNone && !queue_.empty() && queue_.begin()->key.sample <= horizon_)
    run_next_visit();
}

void Scheduler::run_next_visit() {
  const WorkKey key = queue_.begin()->key;
  // Every request for this key leaves the queue before the visit, so nothing the
  // visit does can run the same work again.
  while (!queue_.empty() && queue_.begin()->key == key) {
    const size_t slot_index = queue_.begin()->slot;
    if (slots_[slot_index].pending_is_stale) return stop(Halt::kMissedDeadline);
    erase_pending(slot_index);
    slots_[slot_index].last_done = key;
  }
  last_visit_ = key;
  ++counts_.visits;
  visiting_ = true;
  visit_(key);
  visiting_ = false;
}

void Scheduler::reset() {
  if (halt_ != Halt::kNone) return;
  if (visiting_) return stop(Halt::kCycle);
  if (epoch_ == limits_.largest_counter) return stop(Halt::kCounterOverflow);
  ++epoch_;
  slots_.clear();
  free_slots_.clear();
  queue_.clear();
  horizon_ = 0;
  last_visit_.reset();
}

}  // namespace physics_scheduler
