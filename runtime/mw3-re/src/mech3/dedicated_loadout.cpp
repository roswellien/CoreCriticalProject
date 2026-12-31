#include "mech3/dedicated_loadout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include "mech3/mech_config.h"
#include "mech3/mech_data.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"

namespace mech3 {
namespace {
using znet::DedicatedLoadout;
using znet::DedicatedLoadoutItem;
using Kind = DedicatedLoadoutItem::Kind;

constexpr int32_t kElemental = 7;
constexpr int32_t kEngines = 79;
constexpr int32_t kWeaponGroups = 5;
constexpr int32_t kMostWeapons = 16;  // the MechLab's limit, and the room of WeaponManager
constexpr int32_t kSinksInEngine = 10;

// equip_kind
constexpr int32_t kAms = 0;
constexpr int32_t kArmour = 1;
constexpr int32_t kFerroArmour = 2;
constexpr int32_t kFireControl = 3;
constexpr int32_t kBeagleProbe = 4;
constexpr int32_t kC3Master = 6;
constexpr int32_t kC3Slave = 7;
constexpr int32_t kEcm = 8;
constexpr int32_t kHeatSink = 9;
constexpr int32_t kDoubleHeatSink = 10;
constexpr int32_t kJumpJet = 11;
constexpr int32_t kMasc = 12;
constexpr int32_t kTag = 13;
constexpr int32_t kTargetingComputer = 14;
constexpr int32_t kEquipmentKinds = 15;

// part_id
constexpr int32_t kFirstPart = 1;
constexpr int32_t kLeftArm = 2;
constexpr int32_t kRightArm = 3;
constexpr int32_t kHead = 6;
constexpr int32_t kLastPart = 8;

bool is_sink(int32_t equipment) { return equipment == kHeatSink || equipment == kDoubleHeatSink; }
bool is_armour(int32_t equipment) { return equipment == kArmour || equipment == kFerroArmour; }

template <class Small>
bool fits(int32_t value) {
  return value >= std::numeric_limits<Small>::min() && value <= std::numeric_limits<Small>::max();
}

// Everything here asks for the weights in the same way as the MechLab, so that it works with
// a loaded map and with LabWeaponData.
bool is_weapon_known(int32_t weapon) {
  return weapon_weight(weapon, kClan) > 0.0f || weapon_weight(weapon, kInnerSphere) > 0.0f;
}
// 0 for a weapon that needs no ammunition.
int32_t rounds_in_a_ton(int32_t weapon) {
  const float tons_per_round = ammo_weight(weapon);
  return tons_per_round > 0.0f ? static_cast<int32_t>(std::lround(1.0f / tons_per_round)) : 0;
}

// Null for a chassis that no player can have.
const MechDfn* playable_chassis(int32_t roster) {
  if (roster < 0 || roster >= kBuiltinMechs || roster == kElemental) return nullptr;
  const MechDfn* dfn = mech_dfn(roster);
  return dfn != nullptr && dfn->loaded && dfn->configs != nullptr ? dfn : nullptr;
}

const Config* stock_config(int32_t roster, int32_t variant) {
  if (variant < 0 || variant >= count_stock_variants(roster)) return nullptr;
  return playable_chassis(roster)->configs->configs[static_cast<size_t>(variant)];
}

bool moves_alike(const Config& a, const Config& b) {
  return a.turn_rate == b.turn_rate && a.accel_rate == b.accel_rate &&
         a.decel_rate == b.decel_rate && a.turn_accel == b.turn_accel;
}

std::optional<DedicatedLoadoutItem> read_item(const ConfigItem& from) {
  DedicatedLoadoutItem item;
  int32_t tech = 0;
  if (from.kind() == 1) {
    item.kind = Kind::kWeapon;
    tech = static_cast<const WeaponItem&>(from).tech;
  } else if (from.kind() == 2) {
    item.kind = Kind::kAmmo;
  } else if (from.kind() == 3) {
    item.kind = Kind::kEquipment;
    tech = static_cast<const EquipmentItem&>(from).tech;
  } else {
    return std::nullopt;  // the original never puts the others on a mech
  }
  // The MechLab gives a weapon that was taken out of its group the group -1. The mech gets
  // it in the first group then (WeaponManager::add).
  const int32_t group = from.kind() == 1 && from.group < 0 ? 0 : from.group;
  const bool has_room = fits<uint8_t>(from.id()) && fits<uint8_t>(tech) &&
                        fits<uint16_t>(from.count) && fits<uint8_t>(group) &&
                        fits<int8_t>(from.part);
  if (!has_room) return std::nullopt;
  item.id = static_cast<uint8_t>(from.id());
  item.tech = static_cast<uint8_t>(tech);
  item.count = static_cast<uint16_t>(from.count);
  item.group = static_cast<uint8_t>(group);
  item.place = static_cast<int8_t>(from.part);
  return item;
}

std::string find_weapon_fault(const DedicatedLoadoutItem& item, const MechDfn& chassis) {
  // weapon_has_tech() tests single bits, so that it also finds Clan in tech 3, whose
  // weight the game's tables do not know.
  const bool has_known_tech = item.tech == kClan || item.tech == kInnerSphere;
  const bool exists = item.id < kBuiltinWeapons && has_known_tech &&
                      weapon_has_tech(item.id, item.tech) && is_weapon_known(item.id);
  if (!exists || item.count != 1) return "it has a weapon that does not exist";
  if (item.group >= kWeaponGroups) return "it has a weapon group that does not exist";
  const auto& firepoints = *chassis.firepoints;
  const bool is_mounted = item.place >= 0 && static_cast<size_t>(item.place) < firepoints.size() &&
                          firepoints[static_cast<size_t>(item.place)] != nullptr;
  if (!is_mounted) return "it has a weapon where the chassis has no mounting point";
  return "";
}

std::string find_ammo_fault(const DedicatedLoadoutItem& item) {
  const bool exists = item.id < kBuiltinWeapons && weapon_uses_ammo(item.id) && item.tech == 0;
  if (!exists || rounds_in_a_ton(item.id) == 0) return "it has ammunition that does not exist";
  if (item.count < 1) return "it has ammunition without a round";
  if (item.place < kFirstPart || item.place > kLastPart) return "it has ammunition nowhere";
  return "";
}

// A few of the game's own Clan mechs carry a Beagle probe as Clan equipment, which the
// MechLab does not offer. Who changes only something else keeps it.
bool has_stock_item(const MechDfn& chassis, const DedicatedLoadoutItem& item) {
  const int32_t variants = count_stock_variants(chassis.index);
  for (int32_t i = 0; i < variants; ++i) {
    for (const ConfigItem* own : stock_config(chassis.index, i)->items) {
      const bool is_same_kind = own->kind() == 3 && own->id() == item.id;
      if (is_same_kind && static_cast<const EquipmentItem*>(own)->tech == item.tech) return true;
    }
  }
  return false;
}

std::string find_equipment_fault(const DedicatedLoadoutItem& item, const MechDfn& chassis) {
  const bool has_known_tech = item.tech == kClan || item.tech == kInnerSphere;
  const bool exists = item.id < kEquipmentKinds && !is_armour(item.id) && has_known_tech &&
                      (equip_has_tech(item.id, item.tech) || has_stock_item(chassis, item));
  if (!exists || item.count != 1) return "it has equipment that does not exist";
  const bool needs_room = equip_slots(item.id, item.tech) != 0;
  const bool is_in_a_part = item.place >= kFirstPart && item.place <= kLastPart;
  if (!is_in_a_part && (needs_room || item.place != -1)) return "it has equipment nowhere";
  const bool is_no_place_for_jets =
      item.place == kLeftArm || item.place == kRightArm || item.place == kHead;
  if (item.id == kJumpJet && is_no_place_for_jets) return "it has jump jets in an arm or the head";
  return "";
}

// The MechLab puts at most a ton of ammunition into one item, which needs one slot. Some
// of the game's own mechs have more in one, and keep it when something else is changed.
std::string find_too_large_ammo(const DedicatedLoadout& loadout) {
  for (const DedicatedLoadoutItem& item : loadout.items) {
    if (item.kind != Kind::kAmmo) continue;
    if (item.count <= rounds_in_a_ton(item.id)) continue;
    const auto is_the_same = [&](const DedicatedLoadoutItem& other) {
      return other.kind == item.kind && other.id == item.id && other.count == item.count &&
             other.place == item.place;
    };
    const auto count_in = [&](const DedicatedLoadout& in) {
      return std::count_if(in.items.begin(), in.items.end(), is_the_same);
    };
    std::ptrdiff_t most_in_stock = 0;
    const int32_t variants = count_stock_variants(loadout.roster);
    for (int32_t i = 0; i < variants; ++i) {
      const std::optional<DedicatedLoadout> stock = stock_loadout(loadout.roster, i);
      if (stock) most_in_stock = std::max(most_in_stock, count_in(*stock));
    }
    if (count_in(loadout) > most_in_stock) {
      return "it has more than a ton of ammunition in one place";
    }
  }
  return "";
}

// How many of each the MechLab lets a mech have (LabUnassignedList::can_xa8).
std::string find_fault_in_numbers(const DedicatedLoadout& loadout) {
  std::array<int32_t, kEquipmentKinds> counts = {};
  int32_t weapons = 0;
  int32_t sink_tech = 0;
  for (const DedicatedLoadoutItem& item : loadout.items) {
    if (item.kind == Kind::kWeapon) ++weapons;
    if (item.kind != Kind::kEquipment) continue;
    ++counts[item.id];
    if (!is_sink(item.id)) continue;
    if (sink_tech != 0 && sink_tech != item.tech) return "it has two types of heat sinks";
    sink_tech = item.tech;
  }
  const int32_t wrong_sinks = counts[loadout.has_double_sinks ? kHeatSink : kDoubleHeatSink];
  if (wrong_sinks > 0) return "it has two types of heat sinks";
  if (weapons + counts[kTag] > kMostWeapons) return "it has more than 16 weapons";
  constexpr int32_t kMostOfSome = 5;
  if (counts[kAms] > kMostOfSome || counts[kFireControl] > kMostOfSome) {
    return "it has more than 5 of one kind of equipment";
  }
  for (int32_t single : {kBeagleProbe, kEcm, kMasc, kTag, kTargetingComputer}) {
    if (counts[static_cast<size_t>(single)] > 1) {
      return "it has two of a kind of which one is allowed";
    }
  }
  if (counts[kC3Master] + counts[kC3Slave] > 1) return "it has more than one C3 computer";
  return "";
}

std::string find_armour_fault(const DedicatedLoadout& loadout) {
  const bool has_right_tech =
      loadout.has_ferro_armour
          ? loadout.armour_tech == kClan || loadout.armour_tech == kInnerSphere
          : loadout.armour_tech == kAnyTech;
  if (!has_right_tech) return "it has armour that does not exist";
  int32_t points = 0;
  constexpr size_t kTorsoSections = 3;
  for (size_t i = 0; i < loadout.armour.size(); ++i) {
    points += loadout.armour[i];
    // The front and the back of the torso share the most that a section can have.
    const bool has_back = i < kTorsoSections;
    const int32_t here = loadout.armour[i] + (has_back ? loadout.armour[i + kTorsoSections] : 0);
    const int32_t most = section_most(loadout.roster, static_cast<int32_t>(i));
    if (here > most) return "it has too much armour on one part";
  }
  const float tons = static_cast<float>(loadout.armour_half_tons) * 0.5f;
  if (points > armor_points(loadout.armour_tech, loadout.has_ferro_armour, tons)) {
    return "it has more armour than its weight gives";
  }
  return "";
}

// Every number in it must have been looked at before.
std::unique_ptr<Config> make_config(const DedicatedLoadout& loadout) {
  auto config = std::make_unique<Config>(loadout.roster, "custom");
  config->player_made = 1;
  const Config& base = *stock_config(loadout.roster, loadout.base_variant);
  config->turn_rate = base.turn_rate;
  config->accel_rate = base.accel_rate;
  config->decel_rate = base.decel_rate;
  config->turn_accel = base.turn_accel;
  config->engine = loadout.engine;
  config->xl = loadout.has_xl_engine;
  config->endo_steel = loadout.has_endo_steel;
  config->ferro = loadout.has_ferro_armour;
  config->armor_tech = loadout.armour_tech;
  config->armor_tons = static_cast<float>(loadout.armour_half_tons) * 0.5f;
  std::copy(loadout.armour.begin(), loadout.armour.end(), config->armor);
  config->double_sinks = loadout.has_double_sinks;
  config->sink_tech = kAnyTech;
  config->sinks = kSinksInEngine;
  // Not with add_item and the like: those put some items together into one.
  for (const DedicatedLoadoutItem& from : loadout.items) {
    ConfigItem* item = nullptr;
    if (from.kind == Kind::kWeapon) {
      auto* weapon = new WeaponItem;
      weapon->tech = from.tech;
      item = weapon;
    } else if (from.kind == Kind::kAmmo) {
      item = new AmmoItem;
    } else {
      auto* equipment = new EquipmentItem;
      equipment->tech = from.tech;
      item = equipment;
      if (is_sink(from.id)) {
        ++config->sinks;
        config->sink_tech = from.tech;
      }
    }
    config->items.push_back(item);
    item->set_id(from.id);
    item->count = from.count;
    item->group = from.group;
    item->set_part(from.place);
  }
  config->recount();
  config->modified = 0;
  return config;
}

// What needs room in a part, in an order of its own.
std::vector<std::array<int32_t, 4>> things_in(const Config& config, int32_t part) {
  std::vector<std::array<int32_t, 4>> things;
  const auto& firepoints = *mech_dfn(config.mech)->firepoints;
  for (const ConfigItem* item : config.items) {
    int32_t where = item->part;
    int32_t tech = 0;
    if (item->kind() == 1) {
      const auto firepoint = static_cast<size_t>(item->part);
      where = firepoint < firepoints.size() ? firepoints[firepoint]->part : -1;
      tech = static_cast<const WeaponItem*>(item)->tech;
    } else if (item->kind() == 3) {
      tech = static_cast<const EquipmentItem*>(item)->tech;
    }
    if (where == part) things.push_back({item->kind(), item->id(), tech, item->count});
  }
  std::sort(things.begin(), things.end());
  return things;
}

// One of the game's own Sunders has more in a part than fits, and keeps it when
// something else is changed.
bool is_as_full_in_stock(const Config& config, int32_t part) {
  const int32_t variants = count_stock_variants(config.mech);
  for (int32_t i = 0; i < variants; ++i) {
    const std::optional<DedicatedLoadout> loadout = stock_loadout(config.mech, i);
    if (!loadout) continue;
    // Counted anew: the game counted its own ones before it knew the weapons' sizes.
    const std::unique_ptr<Config> stock = make_config(*loadout);
    const bool has_same_room = stock->free_slots_in(part) == config.free_slots_in(part);
    if (has_same_room && things_in(*stock, part) == things_in(config, part)) return true;
  }
  return false;
}

// The limits that need the whole mech, by the game's own sums.
std::string find_fault_of_whole(const Config& config) {
  if (config.jump_jets() > config.jump_jet_limit()) return "it has too many jump jets";
  for (int32_t part = kFirstPart; part <= kLastPart; ++part) {
    const bool is_too_full = config.free_slots_in(part) < 0;
    if (is_too_full && !is_as_full_in_stock(config, part)) {
      return "there is too much in one of its parts";
    }
  }
  if (config.slots_left() < 0) return "there is too much on it";
  if (!config.validate(false)) return "it is too heavy";
  return "";
}

std::string find_fault_of_custom(const DedicatedLoadout& loadout) {
  const MechDfn* chassis = playable_chassis(loadout.roster);
  if (chassis == nullptr || chassis->firepoints == nullptr) return "the chassis does not exist";
  // Without them every weapon would weigh nothing.
  if (!is_weapon_known(0)) return "the game's weapon tables are not loaded";
  if (stock_config(loadout.roster, loadout.base_variant) == nullptr) {
    return "it is made from a variant that does not exist";
  }
  const bool can_move = loadout.engine < kEngines &&
                        engine_speed(loadout.engine, max_mass(loadout.roster)) > 0.0f;
  if (!can_move) return "it has an engine that does not exist";
  if (loadout.items.size() > DedicatedLoadout::kMostItems) return "there is too much on it";
  for (const DedicatedLoadoutItem& item : loadout.items) {
    std::string fault;
    switch (item.kind) {
      case Kind::kWeapon: fault = find_weapon_fault(item, *chassis); break;
      case Kind::kAmmo: fault = find_ammo_fault(item); break;
      case Kind::kEquipment: fault = find_equipment_fault(item, *chassis); break;
      default: fault = "there is something on it that does not exist"; break;
    }
    if (!fault.empty()) return fault;
  }
  std::string fault = find_fault_in_numbers(loadout);
  if (fault.empty()) fault = find_too_large_ammo(loadout);
  if (fault.empty()) fault = find_armour_fault(loadout);
  if (fault.empty()) fault = find_fault_of_whole(*make_config(loadout));
  return fault;
}
}  // namespace

std::optional<DedicatedLoadout> loadout_of(const Config& config) {
  const double half_tons = static_cast<double>(config.armor_tons) * 2;
  const bool has_room = playable_chassis(config.mech) != nullptr && fits<uint8_t>(config.engine) &&
                        fits<uint8_t>(config.armor_tech) && half_tons >= 0 && half_tons <= 255 &&
                        half_tons == std::floor(half_tons);
  if (!has_room) return std::nullopt;
  DedicatedLoadout loadout;
  loadout.roster = static_cast<uint8_t>(config.mech);
  loadout.engine = static_cast<uint8_t>(config.engine);
  loadout.has_xl_engine = config.xl != 0;
  loadout.has_endo_steel = config.endo_steel != 0;
  loadout.has_ferro_armour = config.ferro != 0;
  loadout.has_double_sinks = config.double_sinks != 0;
  loadout.armour_tech = static_cast<uint8_t>(config.armor_tech);
  loadout.armour_half_tons = static_cast<uint8_t>(half_tons);
  for (size_t i = 0; i < loadout.armour.size(); ++i) {
    if (!fits<uint8_t>(config.armor[i])) return std::nullopt;
    loadout.armour[i] = static_cast<uint8_t>(config.armor[i]);
  }
  const int32_t variants = count_stock_variants(config.mech);
  for (int32_t i = variants - 1; i >= 0; --i) {
    if (moves_alike(*stock_config(config.mech, i), config)) {
      loadout.base_variant = static_cast<uint8_t>(i);
    }
  }
  for (const ConfigItem* from : config.items) {
    if (from->kind() == 3 && is_armour(from->id())) continue;
    const std::optional<DedicatedLoadoutItem> item = read_item(*from);
    if (!item || loadout.items.size() == DedicatedLoadout::kMostItems) return std::nullopt;
    loadout.items.push_back(*item);
  }
  return loadout;
}

int32_t count_stock_variants(int32_t roster) {
  const MechDfn* chassis = playable_chassis(roster);
  if (chassis == nullptr) return 0;
  // They come first, then the training's and the player's own.
  int32_t count = 0;
  for (const Config* config : chassis->configs->configs) {
    if (config == nullptr || config->player_made || config->training) break;
    ++count;
  }
  return count;
}

std::optional<DedicatedLoadout> stock_loadout(int32_t roster, int32_t variant) {
  const Config* config = stock_config(roster, variant);
  return config != nullptr ? loadout_of(*config) : std::nullopt;
}

int32_t find_stock_variant(const DedicatedLoadout& loadout) {
  const int32_t variants = count_stock_variants(loadout.roster);
  for (int32_t i = 0; i < variants; ++i) {
    if (stock_loadout(loadout.roster, i) == loadout) return i;
  }
  return -1;
}

namespace {
DedicatedLoadout with_all_weapons_in_one_group(DedicatedLoadout loadout) {
  for (DedicatedLoadoutItem& item : loadout.items) {
    if (item.kind == Kind::kWeapon) item.group = 0;
  }
  return loadout;
}

// How a pilot groups the weapons is no change to the mech. So as in the original's games
// with stock mechs only, a stock variant stays one.
int32_t find_stock_variant_for_rules(const DedicatedLoadout& loadout) {
  const DedicatedLoadout wanted = with_all_weapons_in_one_group(loadout);
  const int32_t variants = count_stock_variants(loadout.roster);
  for (int32_t i = 0; i < variants; ++i) {
    const std::optional<DedicatedLoadout> stock = stock_loadout(loadout.roster, i);
    if (stock.has_value() && with_all_weapons_in_one_group(*stock) == wanted) return i;
  }
  return -1;
}
}  // namespace

std::string find_loadout_fault(const DedicatedLoadout& loadout) {
  if (find_stock_variant(loadout) >= 0) return "";
  return find_fault_of_custom(loadout);
}

std::string find_rule_fault(const DedicatedLoadout& loadout,
                            const znet::DedicatedMechRules& rules) {
  if (max_mass(loadout.roster) > static_cast<float>(rules.max_tons)) {
    return "it is heavier than this server allows";
  }
  const int32_t variant = find_stock_variant_for_rules(loadout);
  const bool is_custom = variant < 0;
  if (is_custom && !rules.allows_custom) return "this server allows no variants of your own";
  if (rules.stock_variants.empty()) return "";
  const auto allows = [&](const znet::DedicatedStockVariant& allowed) {
    return allowed.roster == loadout.roster && (is_custom || allowed.variant == variant);
  };
  const auto& allowed = rules.stock_variants;
  if (std::any_of(allowed.begin(), allowed.end(), allows)) return "";
  return is_custom ? "this server does not allow this chassis"
                   : "this server does not allow this variant";
}

std::optional<DedicatedLoadout> replacement_loadout(const znet::DedicatedMechRules& rules) {
  std::optional<DedicatedLoadout> best;
  for (int32_t roster = 0; roster < kBuiltinMechs; ++roster) {
    const bool is_heavier = !best || max_mass(roster) > max_mass(best->roster);
    const int32_t variants = is_heavier ? count_stock_variants(roster) : 0;
    for (int32_t i = 0; i < variants; ++i) {
      const std::optional<DedicatedLoadout> stock = stock_loadout(roster, i);
      if (!stock || !find_rule_fault(*stock, rules).empty()) continue;
      best = stock;
      break;
    }
  }
  return best;
}

Config* config_for(const DedicatedLoadout& loadout, std::unique_ptr<Config>* made) {
  const int32_t variant = find_stock_variant(loadout);
  if (variant >= 0) {
    const MechDfn* chassis = playable_chassis(loadout.roster);
    return chassis->configs->configs[static_cast<size_t>(variant)];
  }
  if (!find_fault_of_custom(loadout).empty()) return nullptr;
  *made = make_config(loadout);
  return made->get();
}

}  // namespace mech3
