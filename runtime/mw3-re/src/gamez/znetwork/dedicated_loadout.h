#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "gamez/znetwork/dedicated_rules.h"
#include "gamez/znetwork/wire_bytes.h"

// A mech with everything on it, as the MechLab makes it, between a dedicated server
// and its pilots (ours, development servers only). What the reader accepts is only
// well-formed: mech3::find_loadout_fault says whether the game has such a mech.
namespace znet {

// One thing on the mech. Armour is not among them, it has numbers of its own.
struct DedicatedLoadoutItem {
  // Numbered as the original's items (ConfigItem::kind).
  enum class Kind : uint8_t { kWeapon = 1, kAmmo = 2, kEquipment = 3 };

  Kind kind = Kind::kWeapon;
  uint8_t id = 0;      // in the game's table of weapons or equipment
  uint8_t tech = 0;    // Clan 1, Inner Sphere 2; 0 for ammunition
  uint16_t count = 1;  // rounds of ammunition, otherwise 1
  uint8_t group = 0;   // the weapon group
  // The part of the mech, for a weapon the index of its firepoint. -1: nowhere, for
  // what needs no room.
  int8_t place = -1;

  bool operator==(const DedicatedLoadoutItem& other) const {
    return kind == other.kind && id == other.id && tech == other.tech && count == other.count &&
           group == other.group && place == other.place;
  }
};

struct DedicatedLoadout {
  static constexpr size_t kArmourSections = 11;
  // A mech has room for 51 things that need some.
  static constexpr size_t kMostItems = 64;

  uint8_t roster = 0;  // the chassis
  // The game's own variant that this one was made from: how fast the mech turns and
  // speeds up can only be one of the game's own values.
  uint8_t base_variant = 0;
  uint8_t engine = 0;  // index in the game's table
  bool has_xl_engine = false;
  bool has_endo_steel = false;
  bool has_ferro_armour = false;
  bool has_double_sinks = false;
  uint8_t armour_tech = 0;
  uint8_t armour_half_tons = 0;
  std::array<uint8_t, kArmourSections> armour = {};  // points
  std::vector<DedicatedLoadoutItem> items;

  bool operator==(const DedicatedLoadout& other) const {
    return roster == other.roster && base_variant == other.base_variant &&
           engine == other.engine && has_xl_engine == other.has_xl_engine &&
           has_endo_steel == other.has_endo_steel && has_ferro_armour == other.has_ferro_armour &&
           has_double_sinks == other.has_double_sinks && armour_tech == other.armour_tech &&
           armour_half_tons == other.armour_half_tons && armour == other.armour &&
           items == other.items;
  }
  bool operator!=(const DedicatedLoadout& other) const { return !(*this == other); }
};

constexpr size_t kDedicatedLoadoutHeadBytes = 6 + DedicatedLoadout::kArmourSections + 1;
constexpr size_t kDedicatedLoadoutItemBytes = 7;
constexpr size_t kMostDedicatedLoadoutBytes =
    kDedicatedLoadoutHeadBytes + DedicatedLoadout::kMostItems * kDedicatedLoadoutItemBytes;

inline void write_loadout(WireWriter* out, const DedicatedLoadout& loadout) {
  out->u8(loadout.roster);
  out->u8(loadout.base_variant);
  out->u8(loadout.engine);
  uint8_t flags = 0;
  if (loadout.has_xl_engine) flags |= 1u << 0;
  if (loadout.has_endo_steel) flags |= 1u << 1;
  if (loadout.has_ferro_armour) flags |= 1u << 2;
  if (loadout.has_double_sinks) flags |= 1u << 3;
  out->u8(flags);
  out->u8(loadout.armour_tech);
  out->u8(loadout.armour_half_tons);
  for (uint8_t points : loadout.armour) out->u8(points);
  out->u8(static_cast<uint8_t>(loadout.items.size()));
  for (const DedicatedLoadoutItem& item : loadout.items) {
    out->u8(static_cast<uint8_t>(item.kind));
    out->u8(item.id);
    out->u8(item.tech);
    out->u16(item.count);
    out->u8(item.group);
    out->u8(static_cast<uint8_t>(item.place));
  }
}

inline bool read_loadout(WireReader* in, DedicatedLoadout* out) {
  constexpr uint8_t kKnownFlags = 0x0f;
  out->roster = in->u8();
  out->base_variant = in->u8();
  out->engine = in->u8();
  const uint8_t flags = in->u8();
  out->has_xl_engine = (flags & 1u << 0) != 0;
  out->has_endo_steel = (flags & 1u << 1) != 0;
  out->has_ferro_armour = (flags & 1u << 2) != 0;
  out->has_double_sinks = (flags & 1u << 3) != 0;
  out->armour_tech = in->u8();
  out->armour_half_tons = in->u8();
  for (uint8_t& points : out->armour) points = in->u8();
  const size_t count = in->u8();
  const bool has_room = !in->bad && count <= DedicatedLoadout::kMostItems &&
                        in->remaining() >= count * kDedicatedLoadoutItemBytes;
  if (!has_room || (flags & ~kKnownFlags) != 0) {
    in->bad = true;
    return false;
  }
  out->items.assign(count, {});
  for (DedicatedLoadoutItem& item : out->items) {
    const uint8_t kind = in->u8();
    if (kind < 1 || kind > 3) in->bad = true;
    item.kind = static_cast<DedicatedLoadoutItem::Kind>(kind);
    item.id = in->u8();
    item.tech = in->u8();
    item.count = in->u16();
    item.group = in->u8();
    item.place = static_cast<int8_t>(in->u8());
  }
  return !in->bad;
}

// One of the game's own variants, by the game's numbers.
struct DedicatedStockVariant {
  uint8_t roster = 0;
  uint8_t variant = 0;

  bool operator==(const DedicatedStockVariant& other) const {
    return roster == other.roster && variant == other.variant;
  }
};

// Which mechs the operator allows.
struct DedicatedMechRules {
  static constexpr uint8_t kLeastTons = 30;  // the original lobby's limits
  static constexpr uint8_t kMostTons = 100;
  static constexpr uint8_t kTonsStep = 5;
  static constexpr size_t kMostVariants = 64;

  uint8_t max_tons = kMostTons;
  // Whether pilots may bring variants of their own, of a chassis that is allowed.
  bool allows_custom = true;
  // Empty: all of them. A chassis without one here is not allowed at all.
  std::vector<DedicatedStockVariant> stock_variants;

  bool is_valid() const {
    return max_tons >= kLeastTons && max_tons <= kMostTons && max_tons % kTonsStep == 0 &&
           stock_variants.size() <= kMostVariants;
  }
  bool operator==(const DedicatedMechRules& other) const {
    return max_tons == other.max_tons && allows_custom == other.allows_custom &&
           stock_variants == other.stock_variants;
  }
};

inline void write_mech_rules(WireWriter* out, const DedicatedMechRules& rules) {
  out->u8(rules.max_tons);
  out->u8(rules.allows_custom ? 1 : 0);
  out->u8(static_cast<uint8_t>(rules.stock_variants.size()));
  for (const DedicatedStockVariant& stock : rules.stock_variants) {
    out->u8(stock.roster);
    out->u8(stock.variant);
  }
}

inline bool read_mech_rules(WireReader* in, DedicatedMechRules* out) {
  constexpr size_t kVariantBytes = 2;
  out->max_tons = in->u8();
  const uint8_t custom = in->u8();
  out->allows_custom = custom != 0;
  const size_t count = in->u8();
  const bool has_all = !in->bad && custom <= 1 && count <= DedicatedMechRules::kMostVariants &&
                       in->remaining() >= count * kVariantBytes;
  if (!has_all) {
    in->bad = true;
    return false;
  }
  out->stock_variants.resize(count);
  for (DedicatedStockVariant& stock : out->stock_variants) {
    stock.roster = in->u8();
    stock.variant = in->u8();
  }
  return out->is_valid();
}

// What a pilot wants to have; nothing if it has not said so.
using DedicatedLoadoutChoice = std::optional<DedicatedLoadout>;
using DedicatedLoadoutChoices = std::array<DedicatedLoadoutChoice, kDedicatedPlaces>;

struct DedicatedMechWishes {
  DedicatedMechRules rules;
  DedicatedLoadoutChoices choices;  // by place
};

// The mech that a place of the round really has, as the server's world has made it.
struct DedicatedPlaceMech {
  uint32_t pilot_id = 0;
  // False: the pilot made no choice, or one that is not allowed, and got another mech.
  bool is_own_choice = false;
  DedicatedLoadout loadout;
};
// With zeros after the loadout, so that all of them have the same length.
constexpr size_t kDedicatedPlaceMechBytes = 4 + 1 + kMostDedicatedLoadoutBytes;

inline void write_place_mech(WireWriter* out, const DedicatedPlaceMech& mech) {
  const size_t end = out->b.size() + kDedicatedPlaceMechBytes;
  out->u32(mech.pilot_id);
  out->u8(mech.is_own_choice ? 1 : 0);
  write_loadout(out, mech.loadout);
  out->b.resize(end);
}

inline bool read_place_mech(WireReader* in, DedicatedPlaceMech* out) {
  if (!in->need(kDedicatedPlaceMechBytes)) return false;
  const size_t end = in->at + kDedicatedPlaceMechBytes;
  out->pilot_id = in->u32();
  const uint8_t own_choice = in->u8();
  out->is_own_choice = own_choice != 0;
  const bool is_valid = read_loadout(in, &out->loadout) && own_choice <= 1 && out->pilot_id != 0;
  in->at = end;
  return is_valid;
}

}  // namespace znet
