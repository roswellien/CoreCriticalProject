// The check of the mechs that pilots bring to a dedicated server (#1151). Its input can
// come from a changed game, so most of these loadouts are wrong on purpose.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zutil/zutl_msgdll.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/mech_config.h"
#include "mech3/mech_data.h"
#include "mech3/mech_names.h"
#include "mech3/mech_reader.h"
#include "server/round_world.h"
#include "server/stock_variants.h"

namespace {
using mech3::find_loadout_fault;
using znet::DedicatedLoadout;
using znet::DedicatedLoadoutItem;
using Kind = DedicatedLoadoutItem::Kind;

constexpr int32_t kMadCat = 9;
constexpr int32_t kElemental = 7;
constexpr uint8_t kClan = 1, kInnerSphere = 2;
constexpr int8_t kCentreTorso = 1, kLeftArm = 2, kLeftTorso = 7;
// equip_kind
constexpr uint8_t kArmour = 1, kEcm = 8, kHeatSink = 9, kJumpJet = 11, kTag = 13;

bool have_game() {
  std::error_code ec;
  return std::filesystem::is_regular_file(std::filesystem::path(MW3_GAME_DIR) / "Mech3Msg.dll",
                                          ec);
}

// The server's world, where the check has the game's tables.
struct LoadedWorld {
  mw3server::RoundWorld world;
  bool is_loaded = false;

  explicit LoadedWorld(const char* scratch_name) {
    mw3server::RoundWorldConfig config;
    config.game_dir = MW3_GAME_DIR;
    config.scratch_dir = std::filesystem::path(MW3_TEST_TMP) / scratch_name;
    config.pilot_ids = {1, 2};
    is_loaded = world.load(config) == mw3server::WorldResult::kOk;
    EXPECT(is_loaded);
  }
};

std::vector<DedicatedLoadout> all_stock_loadouts() {
  std::vector<DedicatedLoadout> all;
  for (int32_t roster = 0; roster < mech3::kBuiltinMechs; ++roster) {
    for (int32_t i = 0; i < mech3::count_stock_variants(roster); ++i) {
      const std::optional<DedicatedLoadout> loadout = mech3::stock_loadout(roster, i);
      EXPECT(loadout.has_value());
      if (loadout) all.push_back(*loadout);
    }
  }
  return all;
}

std::vector<uint8_t> bytes_of(const DedicatedLoadout& loadout) {
  znet::WireWriter out;
  znet::write_loadout(&out, loadout);
  return out.b;
}

DedicatedLoadoutItem* first_of(DedicatedLoadout* loadout, Kind kind) {
  for (DedicatedLoadoutItem& item : loadout->items) {
    if (item.kind == kind) return &item;
  }
  return nullptr;
}

// Another weapon group is a change that every mech can have, and makes it a custom one.
bool make_custom(DedicatedLoadout* loadout) {
  DedicatedLoadoutItem* weapon = first_of(loadout, Kind::kWeapon);
  if (weapon == nullptr) return false;
  weapon->group = weapon->group == 4 ? 3 : 4;
  return true;
}

// Less armour on the first section, which also every mech can have.
void remove_armour(DedicatedLoadout* loadout) { loadout->armour[0] = 1; }

DedicatedLoadoutItem equipment(uint8_t id, uint8_t tech, int8_t place) {
  DedicatedLoadoutItem item;
  item.kind = Kind::kEquipment;
  item.id = id, item.tech = tech, item.place = place;
  return item;
}

long how_many(const char* variable, long normally) {
  const char* wanted = std::getenv(variable);
  return wanted != nullptr ? std::atol(wanted) : normally;
}

// Wrong in one to four numbers, as somebody would try who changes a real loadout.
DedicatedLoadout change_at_random(DedicatedLoadout loadout, std::mt19937* random) {
  const auto below = [&](uint32_t limit) { return (*random)() % limit; };
  const auto any_byte = [&] { return static_cast<uint8_t>(below(256)); };
  const auto small = [&] { return static_cast<uint8_t>(below(40)); };
  const uint32_t changes = 1 + below(4);
  for (uint32_t i = 0; i < changes; ++i) {
    DedicatedLoadoutItem* item =
        loadout.items.empty() ? nullptr
                              : &loadout.items[below(static_cast<uint32_t>(loadout.items.size()))];
    switch (below(16)) {
      case 0: loadout.roster = small(); break;
      case 1: loadout.base_variant = below(2) ? small() : any_byte(); break;
      case 2: loadout.engine = any_byte(); break;
      case 3: loadout.has_xl_engine = !loadout.has_xl_engine; break;
      case 4: loadout.has_endo_steel = !loadout.has_endo_steel; break;
      case 5: loadout.has_ferro_armour = !loadout.has_ferro_armour; break;
      case 6: loadout.has_double_sinks = !loadout.has_double_sinks; break;
      case 7: loadout.armour_tech = static_cast<uint8_t>(below(5)); break;
      case 8: loadout.armour_half_tons = any_byte(); break;
      case 9: loadout.armour[below(DedicatedLoadout::kArmourSections)] = any_byte(); break;
      case 10:
        if (item && loadout.items.size() < DedicatedLoadout::kMostItems) {
          const DedicatedLoadoutItem copy = *item;
          loadout.items.push_back(copy);
        }
        break;
      case 11:
        if (item) loadout.items.erase(loadout.items.begin() + (item - loadout.items.data()));
        break;
      case 12:
        if (item) item->id = below(2) ? small() : any_byte();
        break;
      case 13:
        if (item) item->place = static_cast<int8_t>(below(2) ? small() : any_byte());
        break;
      case 14:
        if (item) item->count = static_cast<uint16_t>(below(2) ? below(300) : below(65536));
        break;
      default:
        if (item) item->kind = static_cast<Kind>(1 + below(3)), item->tech = below(5);
        break;
    }
  }
  return loadout;
}
}  // namespace

TEST(dedicated_loadout_takes_all_of_the_games_own) {
  if (!have_game()) return;
  const LoadedWorld game("dedicated_loadout_stock");
  if (!game.is_loaded) return;
  EXPECT(mech3::count_stock_variants(kElemental) == 0);
  EXPECT(mech3::count_stock_variants(-1) == 0 && mech3::count_stock_variants(19) == 0);
  const std::vector<DedicatedLoadout> all = all_stock_loadouts();
  EXPECT(all.size() == 57);
  size_t most_bytes = 0;
  int custom_ones_with_a_fault = 0;
  int32_t expected_variant = 0;
  for (const DedicatedLoadout& stock : all) {
    EXPECT(find_loadout_fault(stock).empty());
    const int32_t variant = mech3::find_stock_variant(stock);
    // The server's list of allowed variants needs them to differ from each other.
    const bool is_same_chassis = &stock != &all.front() && (&stock)[-1].roster == stock.roster;
    expected_variant = is_same_chassis ? expected_variant + 1 : 0;
    EXPECT(variant == expected_variant);
    EXPECT(mech3::stock_loadout(stock.roster, variant) == stock);
    std::unique_ptr<mech3::Config> made;
    const mech3::Config* config = mech3::config_for(stock, &made);
    EXPECT(config != nullptr && !config->player_made && made == nullptr);

    const std::vector<uint8_t> bytes = bytes_of(stock);
    most_bytes = std::max(most_bytes, bytes.size());
    znet::WireReader in(bytes.data(), bytes.size());
    DedicatedLoadout back;
    EXPECT(znet::read_loadout(&in, &back) && in.remaining() == 0 && back == stock);

    // The same mech as a pilot's own one, by the limits of the MechLab.
    DedicatedLoadout custom = stock;
    EXPECT(make_custom(&custom));
    EXPECT(mech3::find_stock_variant(custom) < 0);
    const std::string fault = find_loadout_fault(custom);
    if (!fault.empty()) {
      ++custom_ones_with_a_fault;
      std::printf("  %s %d: %s\n", mech3::mech_name(stock.roster), variant, fault.c_str());
      continue;
    }
    config = mech3::config_for(custom, &made);
    EXPECT(config != nullptr && config == made.get() && config->player_made);
    if (config == nullptr) continue;
    EXPECT(mech3::loadout_of(*config) == custom);
    std::unique_ptr<mech3::Config> unused;
    const mech3::Config* original = mech3::config_for(stock, &unused);
    EXPECT(config->weight(-1) == original->weight(-1));
    EXPECT(config->sinks == original->sinks && config->turn_rate == original->turn_rate);
  }
  std::printf("  the largest one has %zu bytes\n", most_bytes);
  EXPECT(most_bytes <= znet::kMostDedicatedLoadoutBytes);
  EXPECT(custom_ones_with_a_fault == 0);
}

TEST(dedicated_loadout_finds_every_fault) {
  if (!have_game()) return;
  const LoadedWorld game("dedicated_loadout_faults");
  if (!game.is_loaded) return;
  const DedicatedLoadout stock = *mech3::stock_loadout(kMadCat, 0);
  const auto is_refused = [&](const char* what,
                              const std::function<void(DedicatedLoadout*)>& change) {
    DedicatedLoadout loadout = stock;
    change(&loadout);
    std::unique_ptr<mech3::Config> made;
    const std::string fault = find_loadout_fault(loadout);
    const bool is_right = !fault.empty() && mech3::config_for(loadout, &made) == nullptr && !made;
    std::printf("  %s: %s\n", what, is_right ? fault.c_str() : "TAKEN");
    return is_right;
  };
  const auto weapon = [](DedicatedLoadout* l) { return first_of(l, Kind::kWeapon); };
  const auto ammo = [](DedicatedLoadout* l) { return first_of(l, Kind::kAmmo); };
  const auto add = [](DedicatedLoadout* l, const DedicatedLoadoutItem& item, int times) {
    for (int i = 0; i < times; ++i) l->items.push_back(item);
  };

  EXPECT(is_refused("the Elemental", [](auto* l) { l->roster = kElemental; }));
  EXPECT(is_refused("chassis 19", [](auto* l) { l->roster = 19; }));
  EXPECT(is_refused("chassis 255", [](auto* l) { l->roster = 255; }));
  EXPECT(is_refused("base variant", [](auto* l) { l->base_variant = 200; }));
  EXPECT(is_refused("engine 79", [](auto* l) { l->engine = 79; }));
  EXPECT(is_refused("largest engine", [](auto* l) { l->engine = 78; }));  // too heavy

  EXPECT(is_refused("weapon 38", [&](auto* l) { weapon(l)->id = 38; }));
  EXPECT(is_refused("weapon 255", [&](auto* l) { weapon(l)->id = 255; }));
  EXPECT(is_refused("TAG as a weapon", [&](auto* l) { weapon(l)->id = 32; }));
  EXPECT(is_refused("weapon of no tech", [&](auto* l) { weapon(l)->tech = 0; }));
  EXPECT(is_refused("weapon of tech 200", [&](auto* l) { weapon(l)->tech = 200; }));
  EXPECT(is_refused("weapon of both techs", [&](auto* l) { weapon(l)->tech = 3; }));
  // Every weapon of the game with every number for its tech. The weight of an unknown
  // tech would be 0, and with it the largest guns would fit on the smallest mech.
  int unknown_techs_taken = 0;
  for (uint8_t id = 0; id < mech3::kBuiltinWeapons; ++id) {
    for (int tech = 0; tech < 256; ++tech) {
      if (tech == kClan || tech == kInnerSphere) continue;
      DedicatedLoadout loadout = stock;
      weapon(&loadout)->id = id;
      weapon(&loadout)->tech = static_cast<uint8_t>(tech);
      if (find_loadout_fault(loadout).empty()) ++unknown_techs_taken;
    }
  }
  EXPECT(unknown_techs_taken == 0);
  EXPECT(is_refused("two in one", [&](auto* l) { weapon(l)->count = 2; }));
  EXPECT(is_refused("no weapon at all in one", [&](auto* l) { weapon(l)->count = 0; }));
  EXPECT(is_refused("group 5", [&](auto* l) { weapon(l)->group = 5; }));
  EXPECT(is_refused("firepoint -1", [&](auto* l) { weapon(l)->place = -1; }));
  EXPECT(is_refused("firepoint 127", [&](auto* l) { weapon(l)->place = 127; }));

  EXPECT(ammo(&const_cast<DedicatedLoadout&>(stock)) != nullptr);
  EXPECT(is_refused("ammunition for a laser", [&](auto* l) { ammo(l)->id = 4; }));
  EXPECT(is_refused("ammunition 255", [&](auto* l) { ammo(l)->id = 255; }));
  EXPECT(is_refused("no rounds", [&](auto* l) { ammo(l)->count = 0; }));
  EXPECT(is_refused("65535 rounds", [&](auto* l) { ammo(l)->count = 65535; }));
  EXPECT(is_refused("ammunition nowhere", [&](auto* l) { ammo(l)->place = -1; }));
  EXPECT(is_refused("ammunition in part 9", [&](auto* l) { ammo(l)->place = 9; }));

  const auto with = [&](const char* what, const DedicatedLoadoutItem& item, int times) {
    return is_refused(what, [&](DedicatedLoadout* l) {
      // Room and weight for it, so that only its own rule can refuse it.
      l->items.clear();
      add(l, item, times);
    });
  };
  EXPECT(with("equipment 15", equipment(15, kClan, kLeftTorso), 1));
  EXPECT(with("equipment 255", equipment(255, kClan, kLeftTorso), 1));
  EXPECT(with("armour as equipment", equipment(kArmour, 3, kLeftTorso), 1));
  EXPECT(with("equipment of tech 0", equipment(kEcm, 0, kLeftTorso), 1));
  EXPECT(with("equipment in part 0", equipment(kEcm, kClan, 0), 1));
  EXPECT(with("equipment nowhere", equipment(kEcm, kClan, -1), 1));
  EXPECT(with("equipment in part 100", equipment(kEcm, kClan, 100), 1));
  EXPECT(with("two ECM", equipment(kEcm, kClan, kLeftTorso), 2));
  EXPECT(with("two TAG", equipment(kTag, kClan, kLeftTorso), 2));
  EXPECT(with("six AMS", equipment(0, kClan, kLeftTorso), 6));
  EXPECT(with("jump jets in an arm", equipment(kJumpJet, kClan, kLeftArm), 1));
  EXPECT(with("five jump jets", equipment(kJumpJet, kClan, kLeftTorso), 5));
  EXPECT(with("13 in the left torso", equipment(5, kInnerSphere, kLeftTorso), 13));
  EXPECT(with("too much in the centre", equipment(5, kInnerSphere, kCentreTorso), 3));
  EXPECT(is_refused("both kinds of sinks", [&](auto* l) {
    l->items.clear();
    l->has_double_sinks = true;
    add(l, equipment(kHeatSink, kClan, kLeftTorso), 1);
  }));
  EXPECT(is_refused("sinks of both techs", [&](auto* l) {
    l->items.clear();
    l->has_double_sinks = false;
    add(l, equipment(kHeatSink, kClan, kLeftTorso), 1);
    add(l, equipment(kHeatSink, kInnerSphere, kLeftTorso), 1);
  }));
  EXPECT(is_refused("17 weapons", [&](auto* l) {
    const DedicatedLoadoutItem one = *weapon(l);
    l->items.assign(17, one);
  }));
  EXPECT(is_refused("65 things", [&](auto* l) {
    l->items.assign(65, equipment(5, kClan, -1));
  }));

  // What only some of the game's own mechs have, more often than they have it.
  constexpr int32_t kDaishi = 6;
  DedicatedLoadout daishi = *mech3::stock_loadout(kDaishi, 2);
  EXPECT(make_custom(&daishi) && find_loadout_fault(daishi).empty());
  for (size_t i = 0; i < daishi.items.size(); ++i) {
    if (daishi.items[i].kind != Kind::kAmmo) continue;
    DedicatedLoadout more = daishi;
    ++more.items[i].count;
    const std::string fault = find_loadout_fault(more);
    if (!fault.empty()) std::printf("  %d rounds: %s\n", more.items[i].count, fault.c_str());
    more.items[i].count = 10000;
    EXPECT(!find_loadout_fault(more).empty());
  }

  EXPECT(is_refused("armour of a third tech", [](auto* l) { l->armour_tech = 0; }));
  EXPECT(is_refused("a section with 255", [](auto* l) { l->armour[0] = 255; }));
  EXPECT(is_refused("a head with 10", [](auto* l) { l->armour[6] = 10; }));
  EXPECT(is_refused("armour without weight", [](auto* l) { l->armour_half_tons = 0; }));
  EXPECT(is_refused("127 tons of armour", [](auto* l) { l->armour_half_tons = 255; }));

  // Without anything on it, the mech is a poor one, but the MechLab makes it.
  DedicatedLoadout empty = stock;
  empty.items.clear();
  EXPECT(find_loadout_fault(empty).empty());
}

// The server's settings know the game's mechs only from a table of their own.
TEST(dedicated_loadout_names_are_the_games_own) {
  if (!have_game()) return;
  const LoadedWorld game("loadout_names");
  if (!game.is_loaded) return;
  constexpr int32_t kFirstNameMessage = 0xd82;
  int32_t known = 0;
  for (int32_t roster = 0; roster < mech3::kBuiltinMechs; ++roster) {
    const int32_t variants = mech3::count_stock_variants(roster);
    known += variants;
    const std::string chassis = zutl::format_message(kFirstNameMessage + roster, "");
    if (variants > 0) EXPECT(mw3server::chassis_name(roster) == chassis);
    for (int32_t i = 0; i < variants; ++i) {
      const std::string variant = mech3::mech_dfn(roster)->configs->configs[i]->name;
      const auto found = mw3server::find_stock_variant_by_name(chassis + ": " + variant);
      EXPECT(found && found->id.roster == roster && found->id.variant == i);
      EXPECT(found && found->name == chassis + ": " + variant);
      EXPECT(found && static_cast<float>(found->tons) == mech3::max_mass(roster));
    }
    const char next_letter = static_cast<char>('A' + variants - 1);
    const std::string one_more = std::string("Alternate ") + next_letter;
    EXPECT(!mw3server::find_stock_variant_by_name(chassis + ": " + one_more));
  }
  EXPECT(known == 57);
}

// Every limit of weight with and without custom variants, and with three kinds of lists.
TEST(dedicated_loadout_rules_hold_in_every_combination) {
  if (!have_game()) return;
  const LoadedWorld game("loadout_rules");
  if (!game.is_loaded) return;
  constexpr znet::DedicatedStockVariant kMadCatPrimary = {9, 0}, kFireflyPrimary = {8, 0};
  const std::vector<std::vector<znet::DedicatedStockVariant>> lists = {
      {}, {kFireflyPrimary}, {kMadCatPrimary, kFireflyPrimary, {17, 2}}};
  const std::vector<DedicatedLoadout> stock = all_stock_loadouts();
  for (int tons = 30; tons <= 100; tons += 5) {
    for (const bool allows_custom : {false, true}) {
      for (const auto& list : lists) {
        znet::DedicatedMechRules rules;
        rules.max_tons = static_cast<uint8_t>(tons);
        rules.allows_custom = allows_custom;
        rules.stock_variants = list;
        float heaviest = 0;
        for (const DedicatedLoadout& loadout : stock) {
          const auto variant = static_cast<uint8_t>(mech3::find_stock_variant(loadout));
          bool is_listed = list.empty(), has_listed_chassis = list.empty();
          for (const znet::DedicatedStockVariant& allowed : list) {
            if (allowed.roster != loadout.roster) continue;
            has_listed_chassis = true;
            if (allowed.variant == variant) is_listed = true;
          }
          const float mass = mech3::max_mass(loadout.roster);
          const bool is_light_enough = mass <= static_cast<float>(tons);
          const bool is_allowed = mech3::find_rule_fault(loadout, rules).empty();
          EXPECT(is_allowed == (is_light_enough && is_listed));
          if (is_allowed) heaviest = std::max(heaviest, mass);
          DedicatedLoadout regrouped = loadout;
          make_custom(&regrouped);
          EXPECT(mech3::find_rule_fault(regrouped, rules).empty() == is_allowed);
          DedicatedLoadout custom = loadout;
          remove_armour(&custom);
          EXPECT(mech3::find_rule_fault(custom, rules).empty() ==
                 (is_light_enough && allows_custom && has_listed_chassis));
        }
        const auto replacement = mech3::replacement_loadout(rules);
        EXPECT(replacement && mech3::find_rule_fault(*replacement, rules).empty());
        EXPECT(replacement && mech3::max_mass(replacement->roster) == heaviest);
      }
    }
  }
  znet::DedicatedMechRules nothing;
  nothing.max_tons = 30;
  nothing.stock_variants = {kMadCatPrimary};
  EXPECT(!mech3::replacement_loadout(nothing));
}

TEST(dedicated_loadout_survives_a_million_wrong_ones) {
  if (!have_game()) return;
  const LoadedWorld game("dedicated_loadout_random");
  if (!game.is_loaded) return;
  const std::vector<DedicatedLoadout> all = all_stock_loadouts();
  EXPECT(!all.empty());
  if (all.empty()) return;
  const long tries = how_many("MW3_LOADOUT_TRIES", 20000);
  const auto seed = static_cast<uint32_t>(how_many("MW3_LOADOUT_SEED", 1151));
  std::mt19937 random(seed);
  long taken = 0, not_even_read = 0;
  for (long i = 0; i < tries; ++i) {
    DedicatedLoadout loadout = change_at_random(all[random() % all.size()], &random);
    // Every fourth one is damaged on its way, too.
    if (i % 4 == 0) {
      std::vector<uint8_t> bytes = bytes_of(loadout);
      for (int k = 0; k < 3; ++k) bytes[random() % bytes.size()] = static_cast<uint8_t>(random());
      if (random() % 4 == 0) bytes.resize(random() % bytes.size());
      const std::vector<uint8_t> exact(bytes);  // so that a sanitizer sees its end
      znet::WireReader in(exact.data(), exact.size());
      if (!znet::read_loadout(&in, &loadout)) {
        ++not_even_read;
        continue;
      }
    }
    std::unique_ptr<mech3::Config> made;
    const bool is_right = find_loadout_fault(loadout).empty();
    const mech3::Config* config = mech3::config_for(loadout, &made);
    EXPECT(is_right == (config != nullptr));
    if (config == nullptr) continue;
    ++taken;
    EXPECT(config->validate(false) && config->weapon_count() <= 16);
    for (const DedicatedLoadoutItem& item : loadout.items) {
      const bool is_ammo = item.kind == Kind::kAmmo;
      EXPECT(is_ammo ? item.tech == 0 : item.tech == kClan || item.tech == kInnerSphere);
    }
    EXPECT(config->items.size() <= DedicatedLoadout::kMostItems + 1);
  }
  std::printf("  %ld tries: %ld taken, %ld not even read\n", tries, taken, not_even_read);
  EXPECT(taken > 0 && taken < tries);
}
