#include "server/stock_variants.h"

namespace mw3server {
namespace {

struct Chassis {
  uint8_t roster;  // the number in the game's list
  const char* name;
  uint8_t tons;
  uint8_t alternates;  // besides "Primary": "Alternate A", "Alternate B" and so on
};

// Number 7 is the Elemental, which is no mech for a pilot.
constexpr Chassis kChassis[] = {
    {0, "Annihilator", 100, 0}, {1, "Avatar", 70, 3},        {2, "Blackhawk", 50, 4},
    {3, "Bushwacker", 55, 0},   {4, "Cauldron Born", 65, 3}, {5, "Champion", 60, 0},
    {6, "Daishi", 100, 2},      {8, "Firefly", 30, 0},       {9, "Madcat", 75, 4},
    {10, "Orion", 75, 0},       {11, "Owens", 35, 4},        {12, "Puma", 35, 4},
    {13, "Shadowcat", 45, 2},   {14, "Strider", 40, 4},      {15, "Sunder", 90, 2},
    {16, "Supernova", 90, 0},   {17, "Thor", 70, 4},         {18, "Vulture", 60, 3},
};

std::string variant_name(int number) {
  if (number == 0) return "Primary";
  return std::string("Alternate ") + static_cast<char>('A' + number - 1);
}

// In lower case and without spaces: "Mad Cat" and "Madcat" are the same. Everything
// else stays, so that a mistake is not overlooked.
std::string simplified(std::string_view text) {
  std::string out;
  for (const char ch : text) {
    if (ch == ' ') continue;
    const bool is_capital = ch >= 'A' && ch <= 'Z';
    out.push_back(is_capital ? static_cast<char>(ch - 'A' + 'a') : ch);
  }
  return out;
}

}  // namespace

std::optional<StockVariant> find_stock_variant_by_name(std::string_view name) {
  const std::string wanted = simplified(name);
  for (const Chassis& chassis : kChassis) {
    for (uint8_t number = 0; number <= chassis.alternates; ++number) {
      const std::string full_name = std::string(chassis.name) + ": " + variant_name(number);
      if (simplified(full_name) != wanted) continue;
      return StockVariant{{chassis.roster, number}, full_name, chassis.tons};
    }
  }
  return std::nullopt;
}

std::string chassis_name(int32_t roster) {
  for (const Chassis& chassis : kChassis) {
    if (chassis.roster == roster) return chassis.name;
  }
  return "unknown";
}

}  // namespace mw3server
