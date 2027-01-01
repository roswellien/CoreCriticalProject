#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "mech3/mp_stock.h"

// The maps that a dedicated server's rounds can take place on (ours). The original's own
// list (kStockMpMaps) lacks the two of patch 1.2, which its lobby finds by their files.
namespace mech3 {

// By the area inside the boundary. The number of players is only a recommendation.
struct MapSize {
  const char* name;
  float up_to_km2;
  int recommended_players;
};

inline constexpr std::array<MapSize, 6> kMapSizes = {{
    {"X-Small", 2.0f, 2},
    {"Small", 6.0f, 4},
    {"Medium", 18.0f, 8},
    {"Large", 32.0f, 16},
    {"XL", 64.0f, 24},
    {"XXL", 1.0e9f, 32},
}};

constexpr const MapSize& map_size_of(float km2) {
  for (const MapSize& size : kMapSizes) {
    if (km2 <= size.up_to_km2) return size;
  }
  return kMapSizes.back();
}

struct DedicatedMap {
  StockMpMap map;
  // Two regions of the game's files. Outside the first one a pilot is warned, and
  // outside the second one the mech is destroyed.
  const char* warning_region;
  const char* outer_region;
  float km2;  // inside warning_region
};

// The two of patch 1.2 have their names in their own files, not among the game's messages.
constexpr int32_t kNoMapNameMessage = 0;

// Inline, so that there is one table for the whole program: a map is known by its address.
inline constexpr std::array<DedicatedMap, 10> kDedicatedMaps = {{
    {kStockMpMaps[0], "reg_inside_c1m1", "reg_outside_c1m1", 6.87f},
    {kStockMpMaps[1], "reg_inside_c1m3", "reg_outside_c1m3", 14.05f},
    {kStockMpMaps[2], "reg_inside_c2m1", "reg_outside_c2m1", 8.00f},
    {kStockMpMaps[3], "reg_inside_c2m3", "reg_outside_c2m3", 14.19f},
    {kStockMpMaps[4], "reg_inside_c3m3", "reg_outside_c3m3", 24.76f},
    {kStockMpMaps[5], "reg_inside_c3m4", "reg_outside_c3m4", 13.86f},
    {{"c3mp3", "c3", "readermp3.zbd", 2, 3, 0x302, kNoMapNameMessage},
     "reg_inside_mp3c3",
     "reg_outside_mp3c3",
     16.80f},
    {{"c3mp4", "c3", "readermp4.zbd", 2, 4, 0x402, kNoMapNameMessage},
     "reg_inside_mp4c3",
     "reg_outside_mp4c3",
     25.28f},
    {kStockMpMaps[6], "reg_inside_c4m1", "reg_outside_c4m1", 30.11f},
    {kStockMpMaps[7], "reg_inside_c4m3", "reg_outside_c4m3", 47.13f},
}};

constexpr const DedicatedMap* find_dedicated_map(std::string_view id) {
  for (const DedicatedMap& entry : kDedicatedMaps) {
    if (id == entry.map.id) return &entry;
  }
  return nullptr;
}

constexpr const DedicatedMap* find_dedicated_map(uint32_t world_key) {
  for (const DedicatedMap& entry : kDedicatedMaps) {
    if (static_cast<uint32_t>(entry.map.world_key) == world_key) return &entry;
  }
  return nullptr;
}

}  // namespace mech3
