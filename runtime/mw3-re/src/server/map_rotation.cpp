#include "server/map_rotation.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace mw3server {
namespace {

using Maps = std::vector<const mech3::DedicatedMap*>;

size_t count_of(const Maps& maps, const mech3::DedicatedMap* map) {
  return static_cast<size_t>(std::count(maps.begin(), maps.end(), map));
}

// Takes one out of `left` by chance, but not `previous` if there is another one. A map that
// is in there so often that it must take every second turn comes at once, or it would have
// to follow itself in the end.
const mech3::DedicatedMap* take_one(Maps* left, const mech3::DedicatedMap* previous,
                                    std::mt19937* random) {
  Maps candidates;
  for (const mech3::DedicatedMap* map : *left) {
    if (map == previous) continue;
    if (2 * count_of(*left, map) > left->size()) {
      candidates = {map};
      break;
    }
    candidates.push_back(map);
  }
  if (candidates.empty()) candidates = *left;
  std::uniform_int_distribution<size_t> any(0, candidates.size() - 1);
  const mech3::DedicatedMap* const taken = candidates[any(*random)];
  left->erase(std::find(left->begin(), left->end(), taken));
  return taken;
}

}  // namespace

std::vector<const mech3::DedicatedMap*> all_dedicated_maps() {
  Maps maps;
  for (const mech3::DedicatedMap& map : mech3::kDedicatedMaps) maps.push_back(&map);
  return maps;
}

MapRotation::MapRotation(const RotationSettings& settings, uint32_t random_seed)
    : settings_(settings), random_(random_seed) {
  refill();
}

const mech3::DedicatedMap& MapRotation::next() const {
  return chosen_ != nullptr ? *chosen_ : *due_.back();
}

void MapRotation::note_played(const mech3::DedicatedMap& map) {
  forget_failures();
  last_played_ = &map;
  take_out(map);
}

void MapRotation::note_failure(const mech3::DedicatedMap& map) {
  failed_.insert(&map);
  ++failures_in_a_row_;
  take_out(map);
}

bool MapRotation::has_given_up() const {
  constexpr int kLeastFailures = 3;
  if (failures_in_a_row_ < kLeastFailures) return false;
  return std::all_of(settings_.maps.begin(), settings_.maps.end(),
                     [this](const mech3::DedicatedMap* map) { return failed_.count(map) > 0; });
}

void MapRotation::choose_next(const mech3::DedicatedMap& map) {
  forget_failures();
  // One that is due anyway would be played twice.
  chosen_ = &map == due_.back() ? nullptr : &map;
}

void MapRotation::forget_failures() {
  failed_.clear();
  failures_in_a_row_ = 0;
}

void MapRotation::take_out(const mech3::DedicatedMap& map) {
  if (chosen_ == &map) {
    chosen_ = nullptr;
    return;
  }
  // The operator had chosen it, and then chose another one.
  if (due_.back() != &map) return;
  due_.pop_back();
  if (due_.empty()) refill();
  // Chosen while the one before it was loading: it would be played twice.
  if (chosen_ == due_.back()) chosen_ = nullptr;
}

void MapRotation::refill() {
  Maps in_order = settings_.maps;
  if (settings_.is_random) {
    Maps left = std::move(in_order);
    in_order.clear();
    const mech3::DedicatedMap* previous = last_played_;
    while (!left.empty()) {
      previous = take_one(&left, previous, &random_);
      in_order.push_back(previous);
    }
  }
  due_.assign(in_order.rbegin(), in_order.rend());
}

}  // namespace mw3server
