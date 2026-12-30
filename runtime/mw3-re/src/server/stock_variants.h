#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "gamez/znetwork/dedicated_loadout.h"

// The game's own mechs by name, so that a settings file can be checked without the
// game's files. test_dedicated_loadout.cpp compares this with them.
namespace mw3server {

struct StockVariant {
  znet::DedicatedStockVariant id;
  std::string name;  // "Madcat: Alternate A"
  uint8_t tons = 0;
};

// By a name like "Mad Cat: Primary" or "madcat: alternate a": capitals and spaces do not
// matter.
std::optional<StockVariant> find_stock_variant_by_name(std::string_view name);

// "Madcat", or "unknown" for a number that no chassis has.
std::string chassis_name(int32_t roster);

}  // namespace mw3server
