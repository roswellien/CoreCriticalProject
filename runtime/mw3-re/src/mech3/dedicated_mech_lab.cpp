#include "mech3/dedicated_mech_lab.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>

#include "gamez/znetwork/znet_dplay.h"
#include "gamez/zutil/zutl_msgdll.h"
#include "mech3/dedicated_loadout.h"
#include "mech3/dedicated_round.h"
#include "mech3/lab_weapon_data.h"
#include "mech3/mech_config.h"
#include "mech3/pilot.h"

namespace mech3 {

int32_t mech_name_message(int32_t mech);  // mech3/mech_names.h (its Engine clashes with app_hooks.h's)

namespace {
using znet::DedicatedLoadout;
using znet::DedicatedMechRules;

constexpr const char* kNoBuiltinMech = "it is not one of the game's own mechs";
constexpr int32_t kMadCat = 9;  // for a pilot who never chose a mech

struct OwnMech {
  std::optional<DedicatedMechRules> checked_by;
  std::string replaced_because;
};
OwnMech g_own_mech;

struct Lab {
  DedicatedMechRules rules;
  GameSlot* slot = nullptr;
  GameSlot mech_before;
  bool is_accepted = false;
  LabWeaponData weapon_data;
};
std::unique_ptr<Lab> g_lab;  // while it is open

std::optional<DedicatedLoadout> loadout_in(const GameSlot& slot) {
  if (slot.config == nullptr) return stock_loadout(slot.mech >= 0 ? slot.mech : kMadCat, 0);
  return loadout_of(*slot.config);
}

void put_into(GameSlot& slot, const DedicatedLoadout& stock) {
  std::unique_ptr<Config> made;
  const Config* config = config_for(stock, &made);
  if (config == nullptr) return;
  if (slot.mech != stock.roster) {
    slot.skin = 0;  // each chassis has its own
    slot.skin_choice.clear();
  }
  slot.mech = stock.roster;
  slot.set_config(config);
}

void send_choice(const GameSlot& slot) {
  const std::optional<DedicatedLoadout> loadout = loadout_in(slot);
  znet::set_dedicated_mech_choice(loadout);  // also none, instead of an earlier pilot's
  if (!loadout.has_value()) return;
  std::printf("mw3: dedicated server: this pilot's mech is %s, %s\n",
              zutl::format_message(mech_name_message(loadout->roster), nullptr).c_str(),
              find_stock_variant(*loadout) >= 0 ? "a stock variant" : "a variant of its own");
  std::fflush(stdout);
}

bool is_round_running() {
  const znet::DedicatedRoundPhase phase = znet::dedicated_round_status().phase;
  return phase == znet::DedicatedRoundPhase::kLoading ||
         phase == znet::DedicatedRoundPhase::kActive;
}
}  // namespace

void offer_dedicated_mech() {
  g_own_mech = OwnMech{};
  Pilot* pilot = current_pilot();
  // Not multiplayer(): that is only there once a multiplayer game is the current one.
  if (pilot != nullptr && pilot->multi != nullptr) send_choice(pilot->multi->slot);
}

void keep_dedicated_mech_allowed(MultiplayerGame& game) {
  const std::optional<DedicatedMechRules> rules = znet::dedicated_mech_rules();
  if (!rules.has_value() || g_own_mech.checked_by == rules) return;
  g_own_mech.checked_by = rules;
  g_own_mech.replaced_because.clear();

  GameSlot& slot = game.slot;
  const std::optional<DedicatedLoadout> wanted = loadout_in(slot);
  std::string fault = kNoBuiltinMech;
  if (wanted.has_value()) {
    const LabWeaponData weapon_data;
    fault = find_loadout_fault(*wanted);
    if (fault.empty()) fault = find_rule_fault(*wanted, *rules);
  }
  const std::optional<DedicatedLoadout> allowed =
      fault.empty() ? wanted : replacement_loadout(*rules);
  if (fault.empty() && slot.config != nullptr) return;
  if (!allowed.has_value()) return;  // the server does not start with such rules
  put_into(slot, *allowed);
  g_own_mech.replaced_because = fault;
  send_choice(slot);
}

std::string dedicated_replacement_text() {
  if (g_own_mech.replaced_because.empty()) return "";
  return "Your mech was changed, because " + g_own_mech.replaced_because + ".";
}

std::string dedicated_mech_text(const MultiplayerGame& game) {
  const GameSlot& slot = game.slot;
  if (slot.config == nullptr || slot.mech < 0) return "";
  const std::string chassis = zutl::format_message(mech_name_message(slot.mech), nullptr);
  const std::string variant = slot.config->name != nullptr ? slot.config->name : "";
  std::string text = "Your mech: " + chassis + (variant.empty() ? "" : " " + variant);
  constexpr size_t kMostCharacters = 40;  // as many as fit between the lobby's panels
  if (text.size() > kMostCharacters) text = text.substr(0, kMostCharacters - 3) + "...";
  return text;
}

bool can_open_dedicated_lab() {
  return znet::dedicated_mech_rules().has_value() && !is_round_running();
}

void begin_dedicated_lab(MultiplayerGame& game, const DedicatedMechRules& rules) {
  g_lab.reset();  // first, because there may be only one LabWeaponData at a time
  g_lab = std::make_unique<Lab>();
  g_lab->rules = rules;
  g_lab->slot = &game.slot;
  g_lab->mech_before.copy_from(game.slot);
  // The free slots were counted without the weapons' sizes.
  if (game.slot.config != nullptr) game.slot.config->recount();

  // The lab offers the chassis that are in the store, as LobbyScreen::lock_mech does it.
  Store& store = game.store;
  const auto is_chassis = [](ConfigItem* item) {
    const bool is_one = item->kind() == 0;
    if (is_one) delete item;
    return is_one;
  };
  store.items.erase(std::remove_if(store.items.begin(), store.items.end(), is_chassis),
                    store.items.end());
  constexpr int32_t kBuiltinChassis = 19;  // no mod's, which the server does not have
  for (int32_t roster = 0; roster < kBuiltinChassis; ++roster) {
    const int32_t variants = count_stock_variants(roster);
    for (int32_t variant = 0; variant < variants; ++variant) {
      const std::optional<DedicatedLoadout> stock = stock_loadout(roster, variant);
      if (!stock.has_value() || !find_rule_fault(*stock, rules).empty()) continue;
      if (BaseItem* chassis = store.add_mech(roster)) chassis->b10 = 1;
      break;
    }
  }
}

void end_dedicated_lab(MultiplayerGame& game) {
  if (g_lab == nullptr) return;
  if (g_lab->is_accepted) {
    g_own_mech.replaced_because.clear();
    send_choice(game.slot);
  } else {
    game.slot.copy_from(g_lab->mech_before);
  }
  g_lab.reset();
}

bool dedicated_lab_is_open() { return g_lab != nullptr; }

bool dedicated_lab_offers(const Config& variant) {
  // The pilot's own ones are always listed: SAVE works on the list's row of its new copy.
  // ACCEPT refuses those that the rules do not allow.
  if (g_lab == nullptr || variant.player_made) return true;
  const std::optional<DedicatedLoadout> loadout = loadout_of(variant);
  return loadout.has_value() && find_rule_fault(*loadout, g_lab->rules).empty();
}

std::string accept_in_dedicated_lab() {
  if (g_lab == nullptr) return "";
  const std::optional<DedicatedLoadout> loadout = loadout_in(*g_lab->slot);
  std::string fault = kNoBuiltinMech;
  if (loadout.has_value()) fault = find_loadout_fault(*loadout);
  if (fault.empty()) fault = find_rule_fault(*loadout, g_lab->rules);
  g_lab->is_accepted = fault.empty();
  return fault.empty() ? "" : "Not allowed: " + fault + ".";
}

bool dedicated_lab_must_close() { return g_lab != nullptr && dedicated_round_needs_lobby(); }

}  // namespace mech3
