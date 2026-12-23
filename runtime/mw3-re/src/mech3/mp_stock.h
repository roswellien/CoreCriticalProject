#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Stock MechWarrior 3 multiplayer map metadata and demonstrated lobby rule
// bounds, separated from lobby presentation (mp_lobby.cpp) so headless server
// preflight and client UI share one source of truth.
namespace mech3 {

struct StockMpMap {
  const char* id;
  const char* folder;
  const char* reader_file;
  int32_t folder_index;
  int32_t map_number;
  int32_t world_key;
  int32_t message_id;
};

constexpr size_t kStockMpMapCount = 8;

// Ordered base eight multiplayer maps from Mech3.exe 1.2 (mp_lobby.cpp):
// world_key = (map_number << 8) | folder_index, localized via Mech3Msg.dll
// messages 0x320..0x327.
constexpr std::array<StockMpMap, kStockMpMapCount> kStockMpMaps = {{
    {"c1mp1", "c1", "readermp1.zbd", 0, 1, 0x100, 0x320},
    {"c1mp2", "c1", "readermp2.zbd", 0, 2, 0x200, 0x321},
    {"c2mp1", "c2", "readermp1.zbd", 1, 1, 0x101, 0x322},
    {"c2mp2", "c2", "readermp2.zbd", 1, 2, 0x201, 0x323},
    {"c3mp1", "c3", "readermp1.zbd", 2, 1, 0x102, 0x324},
    {"c3mp2", "c3", "readermp2.zbd", 2, 2, 0x202, 0x325},
    {"c4mp1", "c4", "readermp1.zbd", 3, 1, 0x103, 0x326},
    {"c4mp2", "c4", "readermp2.zbd", 3, 2, 0x203, 0x327},
}};

// Demonstrated ordinary lobby bounds (mp_lobby.cpp).
constexpr uint32_t kStockMinPlayers = 2;
constexpr uint32_t kStockMaxPlayers = 8;
constexpr int32_t kStockUnlimitedLimit = 100;
constexpr std::array<int32_t, 6> kStockKillsLimits = {1, 5, 10, 20, 40, kStockUnlimitedLimit};
constexpr std::array<int32_t, 5> kStockTimeLimitsMinutes = {5, 10, 20, 30, kStockUnlimitedLimit};
constexpr int32_t kStockWeightMinTons = 30;
constexpr int32_t kStockWeightMaxTons = 100;
constexpr int32_t kStockWeightStepTons = 5;

constexpr const StockMpMap* find_stock_mp_map(int32_t world_key) {
  for (const StockMpMap& entry : kStockMpMaps) {
    if (entry.world_key == world_key) return &entry;
  }
  return nullptr;
}

}  // namespace mech3
