#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "mech3/dedicated_maps.h"

// Ours (#1151): what a pilot in a dedicated server's lobby reads about its maps.
namespace mech3 {

// As the original's own lobby names it, or the map's id if this game has no name for it.
// Only for use in the lobby: it may open one of the map's files, and closes the reader files
// that a mission would need.
std::string dedicated_map_name(const DedicatedMap& map);

// Whether this game can load it. Those of patch 1.2 are missing from an older game.
bool has_dedicated_map_files(const DedicatedMap& map);

// The lines about the next round's map, each short enough for the lobby. None if the server
// has not told it, or named one that this game does not know. Like dedicated_map_name(),
// only for use in the lobby.
std::vector<std::string> next_map_lines(uint32_t map_key);

}  // namespace mech3
