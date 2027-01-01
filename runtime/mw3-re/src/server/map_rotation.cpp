#include "server/map_rotation.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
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

std::string crowded_maps_warning(const RotationSettings& settings, size_t max_players) {
  std::string names;
  std::set<const mech3::DedicatedMap*> named;
  for (const mech3::DedicatedMap* map : settings.maps) {
    const int recommended = mech3::map_size_of(map->km2).recommended_players;
    const bool is_crowded = static_cast<size_t>(recommended) < max_players;
    if (!is_crowded || !named.insert(map).second) continue;
    names.append(names.empty() ? "" : ", ").append(map->map.id);
    names.append(" (").append(std::to_string(recommended)).append(")");
  }
  if (names.empty()) return "";
  return "max_players is " + std::to_string(max_players) +
         ", but these maps are recommended for fewer: " + names;
}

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
  return chosen_ != nullptr ? *chosen_ : **next_due();
}

void MapRotation::fit_to(size_t player_count) {
  player_count_ = player_count;
  update_least_recommended();
}

void MapRotation::update_least_recommended() {
  int largest = 0;
  for (const mech3::DedicatedMap* map : settings_.maps) {
    if (failed_.count(map) > 0) continue;
    largest = std::max(largest, mech3::map_size_of(map->km2).recommended_players);
  }
  least_recommended_ = std::min(largest, static_cast<int>(player_count_));
  refill_if_none_fits();
}

bool MapRotation::fits(const mech3::DedicatedMap& map) const {
  return mech3::map_size_of(map.km2).recommended_players >= least_recommended_;
}

MapRotation::Maps::const_iterator MapRotation::next_due() const {
  const auto next = std::find_if(due_.rbegin(), due_.rend(),
                                 [this](const mech3::DedicatedMap* map) { return fits(*map); });
  return std::prev(next.base());
}

void MapRotation::refill_if_none_fits() {
  const auto fits_players = [this](const mech3::DedicatedMap* map) { return fits(*map); };
  if (std::none_of(due_.begin(), due_.end(), fits_players)) refill();
}

void MapRotation::note_played(const mech3::DedicatedMap& map) {
  last_played_ = &map;
  take_out(map);  // while it is still the next one
  forget_failures();
}

void MapRotation::note_failure(const mech3::DedicatedMap& map) {
  take_out(map);  // while it is still the next one
  failed_.insert(&map);
  ++failures_in_a_row_;
  update_least_recommended();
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
  chosen_ = &map == *next_due() ? nullptr : &map;
}

void MapRotation::forget_failures() {
  if (failed_.empty()) return;
  failed_.clear();
  failures_in_a_row_ = 0;
  update_least_recommended();
}

void MapRotation::take_out(const mech3::DedicatedMap& map) {
  if (chosen_ == &map) {
    chosen_ = nullptr;
    return;
  }
  // The operator had chosen it, and then chose another one.
  const auto taken = next_due();
  if (*taken != &map) return;
  due_.erase(taken);
  refill_if_none_fits();
  // Chosen while the one before it was loading: it would be played twice.
  if (chosen_ == *next_due()) chosen_ = nullptr;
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
