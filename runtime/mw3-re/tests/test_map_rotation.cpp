#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "server/map_rotation.h"

namespace {

using mech3::DedicatedMap;
using mw3server::MapRotation;
using mw3server::RotationSettings;

const DedicatedMap& map_named(const char* id) {
  const DedicatedMap* map = mech3::find_dedicated_map(id);
  EXPECT(map != nullptr);
  return *map;
}

RotationSettings settings_of(const std::vector<const char*>& ids, bool is_random = false) {
  RotationSettings settings;
  settings.maps.clear();
  for (const char* id : ids) settings.maps.push_back(&map_named(id));
  settings.is_random = is_random;
  return settings;
}

RotationSettings all_maps(bool is_random) {
  RotationSettings settings;
  settings.maps.clear();
  for (const DedicatedMap& map : mech3::kDedicatedMaps) settings.maps.push_back(&map);
  settings.is_random = is_random;
  return settings;
}

std::string play(MapRotation* rotation) {
  const std::string id = rotation->next().map.id;
  rotation->note_played(rotation->next());
  return id;
}

}  // namespace

TEST(map_rotation_in_order_begins_again_at_the_end) {
  MapRotation rotation(settings_of({"c1mp1", "c3mp3", "c1mp1", "c4mp2"}), 1);
  for (int round = 0; round < 3; ++round) {
    EXPECT(play(&rotation) == "c1mp1" && play(&rotation) == "c3mp3");
    EXPECT(play(&rotation) == "c1mp1" && play(&rotation) == "c4mp2");
  }
  MapRotation only_one(settings_of({"c1mp1"}), 1);
  EXPECT(play(&only_one) == "c1mp1" && play(&only_one) == "c1mp1");
}

TEST(map_rotation_next_stays_until_something_was_played) {
  MapRotation rotation(all_maps(true), 5);
  const DedicatedMap* const next = &rotation.next();
  for (int i = 0; i < 10; ++i) EXPECT(&rotation.next() == next);
}

TEST(map_rotation_at_random_plays_every_entry_once_and_none_twice_in_a_row) {
  const std::vector<RotationSettings> lists = {
      all_maps(true), settings_of({"c1mp1", "c2mp1"}, true),
      settings_of({"c1mp1", "c1mp1", "c2mp1", "c2mp2"}, true)};
  for (const RotationSettings& settings : lists) {
    std::map<std::string, size_t> wanted;
    for (const DedicatedMap* map : settings.maps) ++wanted[map->map.id];
    std::set<std::vector<std::string>> orders;
    for (uint32_t seed = 0; seed < 50; ++seed) {
      MapRotation rotation(settings, seed);
      std::string previous;
      for (int turn = 0; turn < 40; ++turn) {
        std::map<std::string, size_t> played;
        std::vector<std::string> order;
        for (size_t i = 0; i < settings.maps.size(); ++i) {
          const std::string id = play(&rotation);
          EXPECT(id != previous);
          previous = id;
          ++played[id];
          order.push_back(id);
        }
        EXPECT(played == wanted);
        orders.insert(order);
      }
    }
    EXPECT(orders.size() > 1);
  }
}

// Here the same map has to follow itself, and that must not stop the rotation.
TEST(map_rotation_at_random_copes_with_one_map_in_most_places) {
  const std::vector<std::vector<const char*>> lists = {
      {"c1mp1"}, {"c1mp1", "c1mp1"}, {"c1mp1", "c1mp1", "c1mp1", "c2mp1"}};
  for (const std::vector<const char*>& ids : lists) {
    MapRotation rotation(settings_of(ids, true), 3);
    std::vector<std::string> played;
    for (size_t i = 0; i < ids.size(); ++i) played.push_back(play(&rotation));
    std::sort(played.begin(), played.end());
    EXPECT(std::equal(played.begin(), played.end(), ids.begin(), ids.end()));
  }
}

TEST(map_rotation_leaves_out_maps_that_are_too_small) {
  // For 2, 8 and 16 players.
  std::map<int, const DedicatedMap*> by_players;
  for (const DedicatedMap& map : mech3::kDedicatedMaps) {
    by_players[mech3::map_size_of(map.km2).recommended_players] = &map;
  }
  EXPECT(by_players.size() >= 2);
  const DedicatedMap* const smallest = by_players.begin()->second;
  const DedicatedMap* const largest = by_players.rbegin()->second;
  const int most_players = by_players.rbegin()->first;

  RotationSettings settings;
  settings.maps = {smallest, largest, smallest};
  MapRotation rotation(settings, 1);
  rotation.fit_to(static_cast<size_t>(most_players));
  for (int round = 0; round < 3; ++round) EXPECT(play(&rotation) == largest->map.id);
  // The operator may choose any map.
  rotation.choose_next(*smallest);
  EXPECT(play(&rotation) == smallest->map.id && play(&rotation) == largest->map.id);
  // More players than any map is meant for: the largest ones.
  rotation.fit_to(1000);
  EXPECT(play(&rotation) == largest->map.id && play(&rotation) == largest->map.id);
  // Most have left again. Now all are played, each as often as it is in the list.
  rotation.fit_to(2);
  int times_smallest = 0;
  for (int round = 0; round < 6; ++round) times_smallest += play(&rotation) == smallest->map.id;
  EXPECT(times_smallest >= 3);

  // The large one is broken: then the others are played, and only when they fail as well
  // the server gives up. After a round that worked it tries the large one again.
  MapRotation broken(settings, 1);
  broken.fit_to(static_cast<size_t>(most_players));
  broken.note_failure(*largest);
  EXPECT(&broken.next() == smallest);
  broken.note_failure(broken.next());
  EXPECT(!broken.has_given_up());
  broken.note_failure(broken.next());
  EXPECT(broken.has_given_up());
  broken.forget_failures();
  broken.note_failure(*largest);
  EXPECT(play(&broken) == smallest->map.id && play(&broken) == largest->map.id);

  // With chance as well, and with every map there is.
  MapRotation random(all_maps(true), 7);
  random.fit_to(static_cast<size_t>(most_players));
  for (int round = 0; round < 40; ++round) {
    const DedicatedMap& map = random.next();
    EXPECT(mech3::map_size_of(map.km2).recommended_players >= most_players);
    random.note_played(map);
  }
}

TEST(map_rotation_warns_of_maps_for_fewer_players) {
  EXPECT(mw3server::crowded_maps_warning(all_maps(false), 2).empty());
  const std::string warning =
      mw3server::crowded_maps_warning(settings_of({"c1mp1", "c1mp1"}), 1000);
  const size_t first = warning.find("c1mp1");
  EXPECT(first != std::string::npos && warning.find("c1mp1", first + 1) == std::string::npos);
  EXPECT(warning.find("1000") != std::string::npos);
}

TEST(map_rotation_gives_up_only_when_every_map_has_failed) {
  MapRotation rotation(settings_of({"c1mp1", "c1mp2", "c2mp1", "c2mp2"}), 1);
  for (int i = 0; i < 3; ++i) rotation.note_failure(rotation.next());
  EXPECT(!rotation.has_given_up() && std::string(rotation.next().map.id) == "c2mp2");
  rotation.note_played(rotation.next());
  for (int i = 0; i < 3; ++i) rotation.note_failure(rotation.next());
  EXPECT(!rotation.has_given_up());
  rotation.note_failure(rotation.next());
  EXPECT(rotation.has_given_up());
  rotation.forget_failures();
  EXPECT(!rotation.has_given_up());

  // A single map gets more than one chance.
  MapRotation only_one(settings_of({"c1mp1"}), 1);
  only_one.note_failure(only_one.next()), only_one.note_failure(only_one.next());
  EXPECT(!only_one.has_given_up());
  only_one.note_failure(only_one.next());
  EXPECT(only_one.has_given_up());
  only_one.choose_next(only_one.next());
  EXPECT(!only_one.has_given_up());
}

TEST(map_rotation_a_chosen_map_comes_first_and_the_due_one_after_it) {
  MapRotation rotation(settings_of({"c1mp1", "c1mp2"}), 1);
  rotation.choose_next(map_named("c4mp1"));  // which is not in the list
  EXPECT(play(&rotation) == "c4mp1" && play(&rotation) == "c1mp1" && play(&rotation) == "c1mp2");
  rotation.choose_next(map_named("c1mp1"));  // which is due anyway
  EXPECT(play(&rotation) == "c1mp1" && play(&rotation) == "c1mp2");
  rotation.choose_next(map_named("c1mp2"));
  rotation.choose_next(map_named("c1mp1"));  // the last word counts
  EXPECT(play(&rotation) == "c1mp1" && play(&rotation) == "c1mp2");
  rotation.choose_next(map_named("c3mp4"));
  rotation.note_failure(rotation.next());
  EXPECT(play(&rotation) == "c1mp1");
}

TEST(map_rotation_keeps_a_map_chosen_while_another_one_loads) {
  MapRotation rotation(settings_of({"c1mp1", "c1mp2"}), 1);
  const DedicatedMap& loading = rotation.next();
  rotation.choose_next(map_named("c4mp1"));
  rotation.note_played(loading);
  EXPECT(std::string(rotation.next().map.id) == "c4mp1");
  // The chosen one loads now, and the operator changes their mind again.
  rotation.choose_next(map_named("c3mp1"));
  rotation.note_failure(map_named("c4mp1"));
  EXPECT(play(&rotation) == "c3mp1" && play(&rotation) == "c1mp2" && play(&rotation) == "c1mp1");
  // One that comes after the loading one anyway is played once.
  const DedicatedMap& second = rotation.next();
  rotation.choose_next(map_named("c1mp1"));
  rotation.note_played(second);
  EXPECT(play(&rotation) == "c1mp1" && play(&rotation) == "c1mp2");
}

TEST(map_rotation_at_random_does_not_repeat_a_map_after_a_failure) {
  for (uint32_t seed = 0; seed < 200; ++seed) {
    MapRotation rotation(settings_of({"c1mp1", "c1mp2", "c2mp1"}, true), seed);
    play(&rotation);
    const std::string last_played = play(&rotation);
    rotation.note_failure(rotation.next());
    EXPECT(rotation.next().map.id != last_played);
  }
}

TEST(map_sizes_follow_the_area_inside_the_boundary) {
  const std::map<std::string, std::string> wanted = {
      {"c1mp1", "Medium"}, {"c1mp2", "Medium"}, {"c2mp1", "Medium"}, {"c2mp2", "Medium"},
      {"c3mp1", "Large"},  {"c3mp2", "Medium"}, {"c3mp3", "Medium"}, {"c3mp4", "Large"},
      {"c4mp1", "Large"},  {"c4mp2", "XL"}};
  EXPECT(wanted.size() == mech3::kDedicatedMaps.size());
  for (const DedicatedMap& map : mech3::kDedicatedMaps) {
    EXPECT(wanted.at(map.map.id) == mech3::map_size_of(map.km2).name);
    EXPECT(map.map.world_key == ((map.map.map_number << 8) | map.map.folder_index));
    EXPECT(mech3::find_dedicated_map(static_cast<uint32_t>(map.map.world_key)) == &map);
  }
  EXPECT(mech3::find_dedicated_map("c9mp9") == nullptr && mech3::find_dedicated_map(0u) == nullptr);
  EXPECT(mech3::map_size_of(1.0f).recommended_players == 2);
  EXPECT(mech3::map_size_of(6.0f).recommended_players == 4);
  EXPECT(mech3::map_size_of(6.1f).recommended_players == 8);
  EXPECT(std::string(mech3::map_size_of(1000.0f).name) == "XXL");
}
