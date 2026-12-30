#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "gamez/znetwork/dedicated_loadout.h"

// Which mechs a dedicated server's pilots may bring (ours, #1151). A loadout can come
// from a changed game, so nothing of it may be used before this has looked at it: the
// original trusts the numbers and uses some of them as an index.
namespace mech3 {

struct Config;

// What the MechLab's or the game's own loadout looks like for the other side. Empty if
// it is none that a pilot could bring.
std::optional<znet::DedicatedLoadout> loadout_of(const Config& config);

// Why a pilot may not have this mech, in words for the pilot. Empty when it is one of
// the game's own, or one that the MechLab could make. Knows the weapons' weights only
// while a map is loaded or with LabWeaponData; else it refuses all but the game's own.
std::string find_loadout_fault(const znet::DedicatedLoadout& loadout);

// The game's own variants of a chassis; the Elemental, which no player can have, has 0.
int32_t count_stock_variants(int32_t roster);
std::optional<znet::DedicatedLoadout> stock_loadout(int32_t roster, int32_t variant);
// Which of them the loadout is, -1 if none.
int32_t find_stock_variant(const znet::DedicatedLoadout& loadout);

// Why the server's operator does not allow this mech, which must have no other fault.
// Empty when it is allowed.
std::string find_rule_fault(const znet::DedicatedLoadout& loadout,
                            const znet::DedicatedMechRules& rules);
// The original's replacement for a mech that is too heavy (LobbyScreen::lock_mech): the
// heaviest one that is allowed, with its first allowed variant. Empty if there is none.
std::optional<znet::DedicatedLoadout> replacement_loadout(const znet::DedicatedMechRules& rules);

// The game's own configuration if there is an equal one, else a new one that `made` then
// owns. It must outlive the mech. Null if the loadout has a fault.
Config* config_for(const znet::DedicatedLoadout& loadout, std::unique_ptr<Config>* made);

}  // namespace mech3
